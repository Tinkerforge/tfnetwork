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

#pragma once

#include <stdint.h>

#include "TFGenericTCPClient.h"

// configuration
#ifndef TF_RCT_POWER_CLIENT_MAX_SCHEDULED_TRANSACTION_COUNT
#define TF_RCT_POWER_CLIENT_MAX_SCHEDULED_TRANSACTION_COUNT 8
#endif

// requests stay blocked until the bootloader magic number was not received for this long.
// the bootloader repeats the magic number every 500 ms
#ifndef TF_RCT_POWER_CLIENT_BOOTLOADER_QUIET_DURATION
#define TF_RCT_POWER_CLIENT_BOOTLOADER_QUIET_DURATION 5_s
#endif

enum class TFRCTPowerClientTransactionResult
{
    Success,
    InvalidArgument,
    Aborted,
    NoTransactionAvailable,
    NotConnected,
    DisconnectedByPeer,
    SendFailed,
    ReceiveFailed,
    Timeout,
    ChecksumMismatch,
    LengthMismatch,
    BootloaderActive,
};

const char *get_tf_rct_power_client_transaction_result_name(TFRCTPowerClientTransactionResult result);

typedef std::function<void(TFRCTPowerClientTransactionResult result, float value)> TFRCTPowerClientTransactionCallback;

struct TFRCTPowerClientTransaction
{
    uint32_t id;
    micros_t timeout;
    TFRCTPowerClientTransactionCallback callback;
    TFRCTPowerClientTransaction *next;
};

class TFRCTPowerClient final : public TFGenericTCPClient
{
public:
    TFRCTPowerClient() {}

    // the response doesn't carry the value type. only use this for IDs of type float,
    // a response with a value that is not 4 bytes long fails with LengthMismatch
    void read_float(uint32_t id, micros_t timeout, TFRCTPowerClientTransactionCallback &&callback);

private:
    void close_hook() override;
    void tick_hook() override;
    bool recv_hook() override;

    bool append_pending_response(uint8_t byte);
    bool discard_pending_response();
    void stop_for_bootloader();
    void finish_pending_transaction(TFRCTPowerClientTransactionResult result, float value);
    void finish_all_transactions(TFRCTPowerClientTransactionResult result);
    void check_pending_transaction_timeout();
    void reset_pending_response();

    TFRCTPowerClientTransaction *pending_transaction        = nullptr;
    micros_t pending_transaction_deadline                   = 0_s;
    TFRCTPowerClientTransaction *scheduled_transaction_head = nullptr;
    bool wait_for_start                                     = true;
    bool escape_pending                                     = false;
    uint8_t pending_response[11]; // command, 1 or 2 length bytes, ID, first 4 value bytes
    size_t pending_response_used                            = 0; // unescaped bytes of the frame received so far
    size_t pending_response_length                          = 0; // 0 until the length field was received
    uint16_t pending_response_actual_checksum               = 0xFFFF;
    uint16_t pending_response_expected_checksum             = 0;
    bool pending_response_contains_bootloader_magic_number  = false;
    uint32_t bootloader_magic_number                        = 0;
    micros_t bootloader_quiet_deadline                      = 0_s;
};

class TFRCTPowerSharedClient final : public TFGenericTCPSharedClient
{
public:
    TFRCTPowerSharedClient(TFRCTPowerClient *client_) : TFGenericTCPSharedClient(client_), client(client_) {}

    void read_float(uint32_t id, micros_t timeout, TFRCTPowerClientTransactionCallback &&callback)
    {
        client->read_float(id, timeout, std::move(callback));
    }

private:
    TFRCTPowerClient *client;
};
