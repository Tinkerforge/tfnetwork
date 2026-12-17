/* TFNetwork
 * Copyright (C) 2024 Matthias Bolte <matthias@tinkerforge.com>
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the
 * Free Software Foundation, Inc., 59 Temple Place - Suite 330,
 * Boston, MA 02111-1307, USA.
 */

#include "TFRCTPowerClient.h"

#include <math.h>
#include <errno.h>
#include <string.h>
#include <lwip/sockets.h>

#include "TFNetwork.h"

#define RCT_POWER_COMMAND_READ            0x01
#define RCT_POWER_COMMAND_RESPONSE        0x05
#define RCT_POWER_COMMAND_LONG_RESPONSE   0x06
#define RCT_POWER_BOOTLOADER_MAGIC_NUMBER 0x50F705AB

static const char *class_name = "TFRCTPowerClient";

static uint16_t crc16ccitt_update(uint16_t checksum, uint8_t byte)
{
    for (size_t k = 0; k < 8; ++k) {
        bool bit = ((byte >> (7 - k)) & 1) == 1;
        bool c15 = ((checksum >> 15) & 1) == 1;

        checksum <<= 1;

        if (c15 ^ bit) {
            checksum ^= 0x1021;
        }
    }

    return checksum;
}

// an odd number of bytes is padded with a zero byte
static uint16_t crc16ccitt(const uint8_t *buffer, size_t length)
{
    uint16_t checksum = 0xFFFF;

    for (size_t i = 0; i < length; ++i) {
        checksum = crc16ccitt_update(checksum, buffer[i]);
    }

    if ((length & 1) != 0) {
        checksum = crc16ccitt_update(checksum, 0);
    }

    return checksum;
}

static size_t get_header_length(uint8_t command)
{
    return command == RCT_POWER_COMMAND_LONG_RESPONSE ? 3 : 2;
}

const char *get_tf_rct_power_client_transaction_result_name(TFRCTPowerClientTransactionResult result)
{
    switch (result) {
    case TFRCTPowerClientTransactionResult::Success:
        return "Success";

    case TFRCTPowerClientTransactionResult::InvalidArgument:
        return "InvalidArgument";

    case TFRCTPowerClientTransactionResult::Aborted:
        return "Aborted";

    case TFRCTPowerClientTransactionResult::NoTransactionAvailable:
        return "NoTransactionAvailable";

    case TFRCTPowerClientTransactionResult::NotConnected:
        return "NotConnected";

    case TFRCTPowerClientTransactionResult::DisconnectedByPeer:
        return "DisconnectedByPeer";

    case TFRCTPowerClientTransactionResult::SendFailed:
        return "SendFailed";

    case TFRCTPowerClientTransactionResult::ReceiveFailed:
        return "ReceiveFailed";

    case TFRCTPowerClientTransactionResult::Timeout:
        return "Timeout";

    case TFRCTPowerClientTransactionResult::ChecksumMismatch:
        return "ChecksumMismatch";

    case TFRCTPowerClientTransactionResult::LengthMismatch:
        return "LengthMismatch";

    case TFRCTPowerClientTransactionResult::BootloaderActive:
        return "BootloaderActive";
    }

    return "<Unknown>";
}

void TFRCTPowerClient::read_float(uint32_t id, micros_t timeout, TFRCTPowerClientTransactionCallback &&callback)
{
    if (!callback) {
        tf_network_debugfln("(...) callback=nullptr");
        return;
    }

    if (timeout < 0_s) {
        callback(TFRCTPowerClientTransactionResult::InvalidArgument, NAN);
        return;
    }

    if (socket_fd < 0) {
        callback(TFRCTPowerClientTransactionResult::NotConnected, NAN);
        return;
    }

    if (bootloader_quiet_deadline != 0_s && !deadline_elapsed(bootloader_quiet_deadline)) {
        callback(TFRCTPowerClientTransactionResult::BootloaderActive, NAN);
        return;
    }

    TFRCTPowerClientTransaction **tail_ptr = &scheduled_transaction_head;
    size_t scheduled_transaction_count = 0;

    while (*tail_ptr != nullptr) {
        tail_ptr = &(*tail_ptr)->next;
        ++scheduled_transaction_count;
    }

    if (scheduled_transaction_count >= TF_RCT_POWER_CLIENT_MAX_SCHEDULED_TRANSACTION_COUNT) {
        callback(TFRCTPowerClientTransactionResult::NoTransactionAvailable, NAN);
        return;
    }

    TFRCTPowerClientTransaction *transaction = new TFRCTPowerClientTransaction;

    transaction->id       = id;
    transaction->timeout  = timeout;
    transaction->callback = std::move(callback);
    transaction->next     = nullptr;

    *tail_ptr = transaction;
}

void TFRCTPowerClient::close_hook()
{
    escape_pending = false;
    bootloader_magic_number = 0;
    bootloader_quiet_deadline = 0_s;

    reset_pending_response();
    finish_all_transactions(TFRCTPowerClientTransactionResult::Aborted);
}

void TFRCTPowerClient::tick_hook()
{
    check_pending_transaction_timeout();

    if (pending_transaction == nullptr && scheduled_transaction_head != nullptr) {
        pending_transaction          = scheduled_transaction_head;
        scheduled_transaction_head   = scheduled_transaction_head->next;
        pending_transaction->next    = nullptr;
        pending_transaction_deadline = calculate_deadline(pending_transaction->timeout);

        uint8_t request[8];

        request[0] = RCT_POWER_COMMAND_READ;
        request[1] = 4; // length
        request[2] = (uint8_t)((pending_transaction->id >> 24) & 0xFF);
        request[3] = (uint8_t)((pending_transaction->id >> 16) & 0xFF);
        request[4] = (uint8_t)((pending_transaction->id >>  8) & 0xFF);
        request[5] = (uint8_t)((pending_transaction->id >>  0) & 0xFF);

        uint16_t checksum = crc16ccitt(request, 6);

        request[6] = (checksum >> 8) & 0xFF;
        request[7] = (checksum >> 0) & 0xFF;

        uint8_t escaped_request[1 + 8 * 2] = "+";
        size_t escaped_request_length = 1;

        for (size_t i = 0; i < sizeof(request); ++i) {
            if (request[i] == '+' || request[i] == '-') {
                escaped_request[escaped_request_length++] = '-';
            }

            escaped_request[escaped_request_length++] = request[i];
        }

        if (!send(escaped_request, escaped_request_length)) {
            int saved_errno = errno;
            finish_pending_transaction(TFRCTPowerClientTransactionResult::SendFailed, NAN);
            disconnect(TFGenericTCPClientDisconnectReason::SocketSendFailed, saved_errno);
        }
    }
}

bool TFRCTPowerClient::recv_hook()
{
    micros_t deadline = calculate_deadline(10_ms);

    while (pending_response_length == 0 || pending_response_used < pending_response_length) {
        if (deadline_elapsed(deadline)) {
            return true;
        }

        uint8_t received_byte;
        ssize_t result = recv(&received_byte, 1);

        if (result < 0) {
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                disconnect(TFGenericTCPClientDisconnectReason::SocketReceiveFailed, errno);
            }

            return false;
        }

        if (result == 0) {
            disconnect(TFGenericTCPClientDisconnectReason::DisconnectedByPeer, -1);
            return false;
        }

        bootloader_magic_number = (bootloader_magic_number << 8) | received_byte;

        // the bootloader doesn't speak the normal protocol, all requests have to be stopped. a valid
        // response can contain the magic number as data, therefore the magic number only counts within
        // a response, if the response turns out to be invalid
        if (bootloader_magic_number == RCT_POWER_BOOTLOADER_MAGIC_NUMBER) {
            if (wait_for_start) {
                stop_for_bootloader();
                return true;
            }

            tf_network_debugfln("() received bootloader magic number within response, checking response first");

            pending_response_contains_bootloader_magic_number = true;
        }

        tf_network_debugfln("() received_byte %u 0x%02x %s| escape_pending %d",
                            received_byte, received_byte, received_byte == '+' ? "+ " : (received_byte == '-' ? "- " : ""),
                            escape_pending ? 1 : 0);

        // a '+' or '-' within a frame is escaped by a preceding '-'. the escape state has to be tracked
        // explicitly, because an escaped '-' must not escape the following byte
        if (escape_pending) {
            escape_pending = false;

            if (!wait_for_start && !append_pending_response(received_byte)) {
                stop_for_bootloader();
                return true;
            }
        }
        else if (received_byte == '-') {
            escape_pending = true;
        }
        else if (received_byte == '+') {
            bool bootloader_magic_number_received = false;

            if (wait_for_start) {
                tf_network_debugfln("() received expected start byte");
            }
            else {
                tf_network_debugfln("() received unexpected start byte, starting new response");

                bootloader_magic_number_received = discard_pending_response();
            }

            reset_pending_response();
            wait_for_start = false;

            if (bootloader_magic_number_received) {
                stop_for_bootloader();
                return true;
            }
        }
        else if (!wait_for_start && !append_pending_response(received_byte)) {
            stop_for_bootloader();
            return true;
        }
    }

    uint8_t command      = pending_response[0];
    size_t header_length = get_header_length(command);
    size_t value_length  = pending_response_length - header_length - 4 - 2;
    uint32_t id          = ((uint32_t)pending_response[header_length + 0] << 24) |
                           ((uint32_t)pending_response[header_length + 1] << 16) |
                           ((uint32_t)pending_response[header_length + 2] <<  8) |
                           ((uint32_t)pending_response[header_length + 3] <<  0);

    // an odd number of bytes is padded with a zero byte
    if (((pending_response_length - 2) & 1) != 0) {
        pending_response_actual_checksum = crc16ccitt_update(pending_response_actual_checksum, 0);
    }

    uint16_t actual_checksum              = pending_response_actual_checksum;
    uint16_t expected_checksum            = pending_response_expected_checksum;
    bool bootloader_magic_number_received = pending_response_contains_bootloader_magic_number;

    reset_pending_response();

    if (actual_checksum == expected_checksum) {
        // the bytes of a valid response must not complete a magic number with the following bytes
        bootloader_magic_number = 0;
    }
    else if (bootloader_magic_number_received) {
        stop_for_bootloader();
        return true;
    }

    if (pending_transaction == nullptr || pending_transaction->id != id) {
        tf_network_debugfln("() received response for unexpected ID 0x%08x, ignoring response", id);
        return true;
    }

    if (actual_checksum != expected_checksum) {
        tf_network_debugfln("() received response for ID 0x%08x with checksum mismatch (actual=0x%04x expected=0x%04x)",
                            id, actual_checksum, expected_checksum);

        finish_pending_transaction(TFRCTPowerClientTransactionResult::ChecksumMismatch, NAN);
        return true;
    }

    if (command != RCT_POWER_COMMAND_RESPONSE || value_length != 4) {
        tf_network_debugfln("() received response for ID 0x%08x with command %u and %zu value bytes, expected a float", id, command, value_length);

        finish_pending_transaction(TFRCTPowerClientTransactionResult::LengthMismatch, NAN);
        return true;
    }

    uint32_t bits = ((uint32_t)pending_response[header_length + 4] << 24) |
                    ((uint32_t)pending_response[header_length + 5] << 16) |
                    ((uint32_t)pending_response[header_length + 6] <<  8) |
                    ((uint32_t)pending_response[header_length + 7] <<  0);
    float value;

    memcpy(&value, &bits, sizeof(value));

    tf_network_debugfln("() received response for ID 0x%08x with value %f", id, static_cast<double>(value));

    finish_pending_transaction(TFRCTPowerClientTransactionResult::Success, value);
    return true;
}

// returns false if the response was discarded and contained the bootloader magic number
bool TFRCTPowerClient::append_pending_response(uint8_t byte)
{
    size_t index = pending_response_used++;

    if (index < sizeof(pending_response)) {
        pending_response[index] = byte;
    }

    if (pending_response_length == 0 || index < pending_response_length - 2) {
        pending_response_actual_checksum = crc16ccitt_update(pending_response_actual_checksum, byte);
    }
    else {
        pending_response_expected_checksum = (uint16_t)((pending_response_expected_checksum << 8) | byte);
    }

    if (index == 0) {
        if (byte != RCT_POWER_COMMAND_RESPONSE && byte != RCT_POWER_COMMAND_LONG_RESPONSE) {
            tf_network_debugfln("() received response with unexpected command %u, ignoring response", byte);
            return !discard_pending_response();
        }
    }
    else if (index + 1 == get_header_length(pending_response[0])) {
        size_t length = pending_response[0] == RCT_POWER_COMMAND_LONG_RESPONSE ? ((size_t)pending_response[1] << 8) | pending_response[2] : pending_response[1];

        if (length < 4) {
            tf_network_debugfln("() received response with length %zu that is too short for an ID, ignoring response", length);
            return !discard_pending_response();
        }
        else {
            pending_response_length = index + 1 + length + 2;
        }
    }

    return true;
}

// returns true if the discarded response contained the bootloader magic number
bool TFRCTPowerClient::discard_pending_response()
{
    bool bootloader_magic_number_received = pending_response_contains_bootloader_magic_number;

    reset_pending_response();

    return bootloader_magic_number_received;
}

void TFRCTPowerClient::stop_for_bootloader()
{
    tf_network_debugfln("() received bootloader magic number, stopping all requests");

    bootloader_magic_number   = 0;
    bootloader_quiet_deadline = calculate_deadline(TF_RCT_POWER_CLIENT_BOOTLOADER_QUIET_DURATION);

    finish_all_transactions(TFRCTPowerClientTransactionResult::BootloaderActive);
}

void TFRCTPowerClient::finish_pending_transaction(TFRCTPowerClientTransactionResult result, float value)
{
    if (pending_transaction != nullptr) {
        TFRCTPowerClientTransactionCallback callback = std::move(pending_transaction->callback);
        pending_transaction->callback = nullptr;

        delete pending_transaction;
        pending_transaction          = nullptr;
        pending_transaction_deadline = 0_s;

        callback(result, value);
    }
}

void TFRCTPowerClient::finish_all_transactions(TFRCTPowerClientTransactionResult result)
{
    finish_pending_transaction(result, NAN);

    TFRCTPowerClientTransaction *scheduled_transaction = scheduled_transaction_head;
    scheduled_transaction_head = nullptr;

    while (scheduled_transaction != nullptr) {
        TFRCTPowerClientTransactionCallback callback = std::move(scheduled_transaction->callback);
        scheduled_transaction->callback = nullptr;

        TFRCTPowerClientTransaction *scheduled_transaction_next = scheduled_transaction->next;

        delete scheduled_transaction;
        scheduled_transaction = scheduled_transaction_next;

        callback(result, NAN);
    }
}

void TFRCTPowerClient::check_pending_transaction_timeout()
{
    if (pending_transaction != nullptr && deadline_elapsed(pending_transaction_deadline)) {
        // an incomplete response that contains the bootloader magic number at the timeout is most
        // likely a long response interrupted by the bootloader, all requests have to be stopped
        if (discard_pending_response()) {
            stop_for_bootloader();
            return;
        }

        finish_pending_transaction(TFRCTPowerClientTransactionResult::Timeout, NAN);
    }
}

void TFRCTPowerClient::reset_pending_response()
{
    wait_for_start                                    = true;
    pending_response_used                             = 0;
    pending_response_length                           = 0;
    pending_response_actual_checksum                  = 0xFFFF;
    pending_response_expected_checksum                = 0;
    pending_response_contains_bootloader_magic_number = false;
}
