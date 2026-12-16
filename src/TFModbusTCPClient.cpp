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

#include "TFModbusTCPClient.h"

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>
#include <lwip/sockets.h>

#include "TFNetwork.h"

static const char *class_name = "TFModbusTCPClient";

const char *get_tf_modbus_tcp_client_transaction_result_name(TFModbusTCPClientTransactionResult result)
{
    switch (result) {
    case TFModbusTCPClientTransactionResult::Success:
        return "Success";

    case TFModbusTCPClientTransactionResult::ModbusIllegalFunction:
        return "ModbusIllegalFunction";

    case TFModbusTCPClientTransactionResult::ModbusIllegalDataAddress:
        return "ModbusIllegalDataAddress";

    case TFModbusTCPClientTransactionResult::ModbusIllegalDataValue:
        return "ModbusIllegalDataValue";

    case TFModbusTCPClientTransactionResult::ModbusServerDeviceFailure:
        return "ModbusServerDeviceFailure";

    case TFModbusTCPClientTransactionResult::ModbusAcknowledge:
        return "ModbusAcknowledge";

    case TFModbusTCPClientTransactionResult::ModbusServerDeviceBusy:
        return "ModbusServerDeviceBusy";

    case TFModbusTCPClientTransactionResult::ModbusMemoryParityError:
        return "ModbusMemoryParityError";

    case TFModbusTCPClientTransactionResult::ModbusGatewayPathUnavailable:
        return "ModbusGatewayPathUnavailable";

    case TFModbusTCPClientTransactionResult::ModbusGatewayTargetDeviceFailedToRespond:
        return "ModbusGatewayTargetDeviceFailedToRespond";

    case TFModbusTCPClientTransactionResult::InvalidArgument:
        return "InvalidArgument";

    case TFModbusTCPClientTransactionResult::Aborted:
        return "Aborted";

    case TFModbusTCPClientTransactionResult::NoTransactionAvailable:
        return "NoTransactionAvailable";

    case TFModbusTCPClientTransactionResult::NotConnected:
        return "NotConnected";

    case TFModbusTCPClientTransactionResult::DisconnectedByPeer:
        return "DisconnectedByPeer";

    case TFModbusTCPClientTransactionResult::SendFailed:
        return "SendFailed";

    case TFModbusTCPClientTransactionResult::ReceiveFailed:
        return "ReceiveFailed";

    case TFModbusTCPClientTransactionResult::Timeout:
        return "Timeout";

    case TFModbusTCPClientTransactionResult::ResponseFrameShorterThanMinimum:
        return "ResponseFrameShorterThanMinimum";

    case TFModbusTCPClientTransactionResult::ResponseFrameLongerThanMaximum:
        return "ResponseFrameLongerThanMaximum";

    case TFModbusTCPClientTransactionResult::ResponseUnitIDMismatch:
        return "ResponseUnitIDMismatch";

    case TFModbusTCPClientTransactionResult::ResponseFunctionCodeMismatch:
        return "ResponseFunctionCodeMismatch";

    case TFModbusTCPClientTransactionResult::ResponseFunctionCodeNotSupported:
        return "ResponseFunctionCodeNotSupported";

    case TFModbusTCPClientTransactionResult::ResponseByteCountMismatch:
        return "ResponseByteCountMismatch";

    case TFModbusTCPClientTransactionResult::ResponseStartAddressMismatch:
        return "ResponseStartAddressMismatch";

    case TFModbusTCPClientTransactionResult::ResponseDataValueMismatch:
        return "ResponseDataValueMismatch";

    case TFModbusTCPClientTransactionResult::ResponseDataCountMismatch:
        return "ResponseDataCountMismatch";

    case TFModbusTCPClientTransactionResult::ResponseAndMaskMismatch:
        return "ResponseAndMaskMismatch";

    case TFModbusTCPClientTransactionResult::ResponseOrMaskMismatch:
        return "ResponseOrMaskMismatch";

    case TFModbusTCPClientTransactionResult::ResponseFrameLengthMismatch:
        return "ResponseFrameLengthMismatch";

    case TFModbusTCPClientTransactionResult::ResponseExceptionCodeUnknown:
        return "ResponseExceptionCodeUnknown";

    case TFModbusTCPClientTransactionResult::ResponsePaddingBitsNotZero:
        return "ResponsePaddingBitsNotZero";
    }

    return "<Unknown>";
}

void TFModbusTCPClient::transact(uint8_t unit_id,
                                 TFModbusTCPFunctionCode function_code,
                                 uint16_t start_address,
                                 uint16_t data_count,
                                 void *buffer,
                                 micros_t timeout,
                                 TFModbusTCPClientTransactionCallback &&callback,
                                 uint16_t transaction_id_mask /*= UINT16_MAX*/)
{
    if (!callback) {
        return;
    }

    if (buffer == nullptr) {
        callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Data pointer is null");
        return;
    }

    size_t end_address = start_address + data_count - 1;

    switch (function_code) {
    case TFModbusTCPFunctionCode::ReadCoils:
        if (data_count < TF_MODBUS_TCP_MIN_READ_COIL_COUNT || data_count > TF_MODBUS_TCP_MAX_READ_COIL_COUNT) {
            callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Data count is out-of-range");
            return;
        }

        if (end_address > TF_MODBUS_TCP_MAX_END_ADDRESS) {
            callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Start address plus data count is out-of-range");
            return;
        }

        break;

    case TFModbusTCPFunctionCode::ReadDiscreteInputs:
        if (data_count < TF_MODBUS_TCP_MIN_READ_COIL_COUNT || data_count > TF_MODBUS_TCP_MAX_READ_COIL_COUNT) {
            callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Data count is out-of-range");
            return;
        }

        if (end_address > TF_MODBUS_TCP_MAX_END_ADDRESS) {
            callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Start address plus data count is out-of-range");
            return;
        }

        break;

    case TFModbusTCPFunctionCode::ReadHoldingRegisters:
        if (data_count < TF_MODBUS_TCP_MIN_READ_REGISTER_COUNT || data_count > TF_MODBUS_TCP_MAX_READ_REGISTER_COUNT) {
            callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Data count is out-of-range");
            return;
        }

        if (end_address > TF_MODBUS_TCP_MAX_END_ADDRESS) {
            callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Start address plus data count is out-of-range");
            return;
        }

        break;

    case TFModbusTCPFunctionCode::ReadInputRegisters:
        if (data_count < TF_MODBUS_TCP_MIN_READ_REGISTER_COUNT || data_count > TF_MODBUS_TCP_MAX_READ_REGISTER_COUNT) {
            callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Data count is out-of-range");
            return;
        }

        if (end_address > TF_MODBUS_TCP_MAX_END_ADDRESS) {
            callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Start address plus data count is out-of-range");
            return;
        }

        break;

    case TFModbusTCPFunctionCode::WriteSingleCoil:
        if (data_count != 1) {
            callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Data count is out-of-range");
            return;
        }

        if ((static_cast<uint8_t *>(buffer)[0] | 0x01) != 0x01) {
            callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Data value is out-of-range");
            return;
        }

        break;

    case TFModbusTCPFunctionCode::WriteSingleRegister:
        if (data_count != 1) {
            callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Data count is out-of-range");
            return;
        }

        break;

    case TFModbusTCPFunctionCode::WriteMultipleCoils:
        if (data_count < TF_MODBUS_TCP_MIN_WRITE_COIL_COUNT || data_count > TF_MODBUS_TCP_MAX_WRITE_COIL_COUNT) {
            callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Data count is out-of-range");
            return;
        }

        if (end_address > TF_MODBUS_TCP_MAX_END_ADDRESS) {
            callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Start address plus data count is out-of-range");
            return;
        }

        if ((data_count % 8) != 0 &&
            (static_cast<uint8_t *>(buffer)[(data_count + 7) / 8 - 1] | ((1u << (data_count % 8)) - 1)) != ((1u << (data_count % 8)) - 1)) {
            callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Data value is out-of-range");
            return;
        }

        break;

    case TFModbusTCPFunctionCode::WriteMultipleRegisters:
        if (data_count < TF_MODBUS_TCP_MIN_WRITE_REGISTER_COUNT || data_count > TF_MODBUS_TCP_MAX_WRITE_REGISTER_COUNT) {
            callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Data count is out-of-range");
            return;
        }

        if (end_address > TF_MODBUS_TCP_MAX_END_ADDRESS) {
            callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Start address plus data count is out-of-range");
            return;
        }

        break;

    case TFModbusTCPFunctionCode::MaskWriteRegister:
        if (data_count != 2) {
            callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Data count is out-of-range");
            return;
        }

        break;

    default:
        callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Function code is out-of-range");
        return;
    }

    if (timeout < 0_s) {
        callback(TFModbusTCPClientTransactionResult::InvalidArgument, "Timeout is negative");
        return;
    }

    if (socket_fd < 0) {
        callback(TFModbusTCPClientTransactionResult::NotConnected, nullptr);
        return;
    }

    TFModbusTCPClientTransaction **tail_ptr = &scheduled_transaction_head;
    size_t scheduled_transaction_count = 0;

    while (*tail_ptr != nullptr) {
        tail_ptr = &(*tail_ptr)->next;
        ++scheduled_transaction_count;
    }

    if (scheduled_transaction_count >= TF_MODBUS_TCP_CLIENT_MAX_SCHEDULED_TRANSACTION_COUNT) {
        callback(TFModbusTCPClientTransactionResult::NoTransactionAvailable, nullptr);
        return;
    }

    TFModbusTCPClientTransaction *transaction = new TFModbusTCPClientTransaction;

    transaction->unit_id             = unit_id;
    transaction->function_code       = function_code;
    transaction->start_address       = start_address;
    transaction->data_count          = data_count;
    transaction->buffer              = buffer;
    transaction->timeout             = timeout;
    transaction->callback            = std::move(callback);
    transaction->transaction_id_mask = transaction_id_mask;
    transaction->next                = nullptr;

    *tail_ptr = transaction;
}

void TFModbusTCPClient::close_hook()
{
    reset_pending_response();
    finish_all_transactions(TFModbusTCPClientTransactionResult::Aborted, "Connection got closed");
}

void TFModbusTCPClient::tick_hook()
{
    check_pending_transaction_timeout();

    if (pending_transaction != nullptr && pending_transaction_ticks < UINT32_MAX) {
        ++pending_transaction_ticks;
    }

    if (pending_transaction == nullptr && scheduled_transaction_head != nullptr) {
        pending_transaction          = scheduled_transaction_head;
        scheduled_transaction_head   = scheduled_transaction_head->next;
        pending_transaction->next    = nullptr;
        pending_transaction_id       = (next_transaction_id++) & pending_transaction->transaction_id_mask;
        pending_transaction_deadline = calculate_deadline(pending_transaction->timeout);
        pending_transaction_ticks    = 0;
        pending_transaction_recvs    = 0;
        pending_transaction_since    = now_us();

        TFModbusTCPRequest request;
        size_t payload_length;

        request.header.transaction_id = htons(pending_transaction_id);
        request.header.protocol_id    = htons(0);
        request.header.unit_id        = pending_transaction->unit_id;

        request.payload.function_code = static_cast<uint8_t>(pending_transaction->function_code);
        request.payload.start_address = htons(pending_transaction->start_address);

        switch (pending_transaction->function_code) {
        case TFModbusTCPFunctionCode::ReadCoils:
        case TFModbusTCPFunctionCode::ReadDiscreteInputs:
        case TFModbusTCPFunctionCode::ReadHoldingRegisters:
        case TFModbusTCPFunctionCode::ReadInputRegisters:
            request.payload.data_count = htons(pending_transaction->data_count);
            payload_length             = tf_network_endof(TFModbusTCPRequestPayload, data_count);
            break;

        case TFModbusTCPFunctionCode::WriteSingleCoil:
            request.payload.data_value = htons(static_cast<uint8_t *>(pending_transaction->buffer)[0] != 0 ? 0xFF00 : 0x0000);
            payload_length             = tf_network_endof(TFModbusTCPRequestPayload, data_value);
            break;

        case TFModbusTCPFunctionCode::WriteSingleRegister:
            if (register_byte_order == TFModbusTCPByteOrder::Host) {
                request.payload.data_value = htons(static_cast<uint16_t *>(pending_transaction->buffer)[0]);
            }
            else { // TFModbusTCPByteOrder::Network
                request.payload.data_value = static_cast<uint16_t *>(pending_transaction->buffer)[0];
            }

            payload_length = tf_network_endof(TFModbusTCPRequestPayload, data_value);
            break;

        case TFModbusTCPFunctionCode::WriteMultipleCoils:
            request.payload.data_count = htons(pending_transaction->data_count);
            request.payload.byte_count = (pending_transaction->data_count + 7) / 8;
            payload_length             = offsetof(TFModbusTCPRequestPayload, coil_values) + request.payload.byte_count;

            memcpy(request.payload.coil_values, pending_transaction->buffer, request.payload.byte_count);
            break;

        case TFModbusTCPFunctionCode::WriteMultipleRegisters:
            request.payload.data_count = htons(pending_transaction->data_count);
            request.payload.byte_count = pending_transaction->data_count * 2;
            payload_length             = offsetof(TFModbusTCPRequestPayload, register_values) + request.payload.byte_count;

            if (register_byte_order == TFModbusTCPByteOrder::Host) {
                uint16_t *buffer = static_cast<uint16_t *>(pending_transaction->buffer);

                for (size_t i = 0; i < pending_transaction->data_count; ++i) {
                    request.payload.register_values[i] = htons(buffer[i]);
                }
            }
            else { // TFModbusTCPByteOrder::Network
                memcpy(request.payload.register_values, pending_transaction->buffer, request.payload.byte_count);
            }

            break;

        case TFModbusTCPFunctionCode::MaskWriteRegister:
            if (register_byte_order == TFModbusTCPByteOrder::Host) {
                request.payload.and_mask = htons(static_cast<uint16_t *>(pending_transaction->buffer)[0]);
                request.payload.or_mask  = htons(static_cast<uint16_t *>(pending_transaction->buffer)[1]);
            }
            else { // TFModbusTCPByteOrder::Network
                request.payload.and_mask = static_cast<uint16_t *>(pending_transaction->buffer)[0];
                request.payload.or_mask  = static_cast<uint16_t *>(pending_transaction->buffer)[1];
            }

            payload_length = tf_network_endof(TFModbusTCPRequestPayload, or_mask);
            break;

        default:
            return; // unreachable, just here to stop the compiler from warning about "payload_length may be used uninitialized"
        }

        request.header.frame_length = htons(TF_MODBUS_TCP_FRAME_IN_HEADER_LENGTH + payload_length);

        if (!send(request.bytes, sizeof(request.header) + payload_length)) {
            int saved_errno = errno;
            char error_message[128];

            snprintf(error_message, sizeof(error_message), "%s (%d)", strerror(saved_errno), saved_errno);
            finish_pending_transaction(TFModbusTCPClientTransactionResult::SendFailed, error_message);
            disconnect(TFGenericTCPClientDisconnectReason::SocketSendFailed, saved_errno);
        }
    }
}

bool TFModbusTCPClient::recv_hook()
{
    char error_message[128];

    check_pending_transaction_timeout();

    size_t pending_response_header_missing = sizeof(pending_response.header) - pending_response_header_used;

    if (pending_response_header_missing > 0) {
        // receive missing response header
        ssize_t result = recv(pending_response.header.bytes + pending_response_header_used, pending_response_header_missing);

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

        if (pending_transaction != nullptr && pending_transaction_recvs < UINT32_MAX) {
            ++pending_transaction_recvs;
        }

        pending_response_header_used    += result;
        pending_response_header_missing -= result;

        if (pending_response_header_missing > 0) {
            return true;
        }

        // check response header
        pending_response.header.transaction_id = ntohs(pending_response.header.transaction_id);
        pending_response.header.protocol_id    = ntohs(pending_response.header.protocol_id);
        pending_response.header.frame_length   = ntohs(pending_response.header.frame_length);

        // the spec requires to handle other protocols than Modbus by discarding their responses,
        // but in the wild a mixed protocol device has never been observed. therefore the simple
        // solution is choosen to not deal with other protocols than Modbus at all
        if (pending_response.header.protocol_id != 0) {
            tf_network_debugfln("() protocol ID is unsupported (pending_response.header.protocol_id=%u)", pending_response.header.protocol_id);

            disconnect(TFGenericTCPClientDisconnectReason::ProtocolError, -1);
            return false;
        }

        if (pending_response.header.frame_length < TF_MODBUS_TCP_MIN_FRAME_LENGTH) {
            tf_network_debugfln("() frame too short (pending_response.header.frame_length=%u min_frame_length=%u)",
                                pending_response.header.frame_length, TF_MODBUS_TCP_MIN_FRAME_LENGTH);

            snprintf(error_message, sizeof(error_message), "Actual frame length is %u, minimum is %u", pending_response.header.frame_length, TF_MODBUS_TCP_MIN_FRAME_LENGTH);
            finish_pending_transaction(pending_response.header.transaction_id, TFModbusTCPClientTransactionResult::ResponseFrameShorterThanMinimum, error_message);
            disconnect(TFGenericTCPClientDisconnectReason::ProtocolError, -1);
            return false;
        }

        if (pending_response.header.frame_length > TF_MODBUS_TCP_MAX_FRAME_LENGTH) {
            tf_network_debugfln("() frame too long (pending_response.header.frame_length=%u max_frame_length=%u)",
                                pending_response.header.frame_length, TF_MODBUS_TCP_MAX_FRAME_LENGTH);

            snprintf(error_message, sizeof(error_message), "Actual frame length is %u, maximum is %u", pending_response.header.frame_length, TF_MODBUS_TCP_MAX_FRAME_LENGTH);
            finish_pending_transaction(pending_response.header.transaction_id, TFModbusTCPClientTransactionResult::ResponseFrameLongerThanMaximum, error_message);
            disconnect(TFGenericTCPClientDisconnectReason::ProtocolError, -1);
            return false;
        }
    }

    size_t pending_response_payload_missing = pending_response.header.frame_length - TF_MODBUS_TCP_FRAME_IN_HEADER_LENGTH - pending_response_payload_used;

    if (pending_response_payload_missing > 0) {
        if (receive_response_payload(pending_response_payload_missing) <= 0) {
            return false;
        }

        return true;
    }

    // the Sungrow WiNet-S dongle (confirmed on WiNet-S firmware M_WiNet-S_V01_V01_A) has a bug in its
    // Modbus/TCP server resulting in sending exception responses with a frame length of 2 instead of 3
    //
    // https://github.com/pymodbus-dev/pymodbus/issues/1924
    // https://github.com/pymodbus-dev/pymodbus/issues/2151
    // https://github.com/pymodbus-dev/pymodbus/commit/fa935db71627bf57ecee8f4a932e048eb086f02b
    // https://github.com/AlexanderLanin/homeassistant-sungrow/blob/4494ee539261af424ba0372140f3198328fe5c72/custom_components/sungrow/core/modbus_py.py#L29
    //
    // detect this case here and patch the response
    if (pending_response.header.frame_length == 2 && (pending_response.payload.function_code & 0x80) != 0) {
        int readable;

        if (ioctl(socket_fd, FIONREAD, &readable) < 0) {
            int saved_errno = errno;

            snprintf(error_message, sizeof(error_message), "%s (%d)", strerror(saved_errno), saved_errno);
            finish_pending_transaction(pending_response.header.transaction_id, TFModbusTCPClientTransactionResult::ReceiveFailed, error_message);
            disconnect(TFGenericTCPClientDisconnectReason::SocketIoctlFailed, saved_errno);
            return false;
        }

        // FIXME: in case the missing response byte would arrive late then this request would be discarded with
        //        a ResponseFrameLengthMismatch error and the late arriving response byte would be wrongly read as the first
        //        byte of the next response. in the wild this behavior has not been observed
        if (readable == 1) {
            ssize_t result = receive_response_payload(readable);

            if (result <= 0) {
                return false;
            }

            tf_network_debugfln("() appending trailing data to payload (pending_response.header.frame_length=%u+%zd)",
                                pending_response.header.frame_length, result);

            pending_response.header.frame_length += result;
        }
    }

    if (pending_transaction == nullptr) {
        tf_network_debugfln("() no pending transaction for response");

        reset_pending_response();
        return true;
    }

    if (pending_transaction_id != pending_response.header.transaction_id) {
        tf_network_debugfln("() transaction ID mismatch (pending_response.header.transaction_id=%u pending_transaction_id=%u)",
                            pending_response.header.transaction_id, pending_transaction_id);

        reset_pending_response();
        return true;
    }

    // the spec is inconsistent: https://www.modbus.org/file/secure/messagingimplementationguide.pdf
    //
    // client §4.4.1.3: For a directly connected server, the TCP connection identifies the device,
    //                  so the response Unit ID is insignificant and "must be discarded." Behind a
    //                  gateway, the Unit ID identifies the downstream device and is meaningful.
    //
    // server §4.4.2.5: Copy the Unit ID from the request into the response.
    //
    // the server is required to always copy the unit ID from the request to the response. this means
    // this can always be checked, even if the unit ID is considered insignificant by the spec
    if (pending_transaction->unit_id != pending_response.header.unit_id) {
        tf_network_debugfln("() unit ID mismatch (pending_response.header.unit_id=%u pending_transaction->unit_id=%u)",
                            pending_response.header.unit_id, pending_transaction->unit_id);

        snprintf(error_message, sizeof(error_message), "Actual unit ID is %u, expected is %u", pending_response.header.unit_id, pending_transaction->unit_id);
        reset_pending_response();
        finish_pending_transaction(TFModbusTCPClientTransactionResult::ResponseUnitIDMismatch, error_message);
        return true;
    }

    if (pending_transaction->function_code != static_cast<TFModbusTCPFunctionCode>(pending_response.payload.function_code & 0x7F)) {
        tf_network_debugfln("() function code mismatch (pending_response.payload.function_code=0x%02x pending_transaction->function_code=0x%02x)",
                            pending_response.payload.function_code, static_cast<uint8_t>(pending_transaction->function_code));

        snprintf(error_message, sizeof(error_message), "Actual function code is 0x%02x, expected is 0x%02x or 0x%02x",
                 pending_response.payload.function_code, static_cast<uint8_t>(pending_transaction->function_code), static_cast<uint8_t>(pending_transaction->function_code) | 0x80);
        reset_pending_response();
        finish_pending_transaction(TFModbusTCPClientTransactionResult::ResponseFunctionCodeMismatch, error_message);
        return true;
    }

    if ((pending_response.payload.function_code & 0x80) != 0) {
        uint16_t expected_frame_length = TF_MODBUS_TCP_FRAME_IN_HEADER_LENGTH
                                       + tf_network_endof(TFModbusTCPResponsePayload, exception_code);

        if (pending_response.header.frame_length != expected_frame_length) {
            tf_network_debugfln("() frame length mismatch (frame_length=%u expected_frame_length=%u)",
                                pending_response.header.frame_length, expected_frame_length);

            snprintf(error_message, sizeof(error_message), "Actual frame length is %u, expected is %u", pending_response.header.frame_length, expected_frame_length);
            reset_pending_response();
            finish_pending_transaction(TFModbusTCPClientTransactionResult::ResponseFrameLengthMismatch, error_message);
            return true;
        }

        tf_network_debugfln("() exception response (pending_response.payload.exception_code=0x%02x)", pending_response.payload.exception_code);

        switch (static_cast<TFModbusTCPExceptionCode>(pending_response.payload.exception_code)) {
        case TFModbusTCPExceptionCode::IllegalFunction:
        case TFModbusTCPExceptionCode::IllegalDataAddress:
        case TFModbusTCPExceptionCode::IllegalDataValue:
        case TFModbusTCPExceptionCode::ServerDeviceFailure:
        case TFModbusTCPExceptionCode::Acknowledge:
        case TFModbusTCPExceptionCode::ServerDeviceBusy:
        case TFModbusTCPExceptionCode::MemoryParityError:
        case TFModbusTCPExceptionCode::GatewayPathUnavailable:
        case TFModbusTCPExceptionCode::GatewayTargetDeviceFailedToRespond:
            reset_pending_response();
            finish_pending_transaction(static_cast<TFModbusTCPClientTransactionResult>(pending_response.payload.exception_code), nullptr);
            return true;

        default:
            snprintf(error_message, sizeof(error_message), "Unknown exception code 0x%02x", pending_response.payload.exception_code);
            reset_pending_response();
            finish_pending_transaction(TFModbusTCPClientTransactionResult::ResponseExceptionCodeUnknown, error_message);
            return true;
        }
    }

    uint16_t expected_frame_length;
    uint8_t expected_byte_count = 0;
    bool copy_coil_values       = false;
    bool copy_register_values   = false;
    bool check_start_address    = false;
    bool check_data_value       = false;
    uint16_t expected_data_value; // as TFModbusTCPByteOrder::Host
    bool check_data_count       = false;
    bool check_and_mask         = false;
    uint16_t expected_and_mask;   // as TFModbusTCPByteOrder::Host
    bool check_or_mask          = false;
    uint16_t expected_or_mask;    // as TFModbusTCPByteOrder::Host

    switch (static_cast<TFModbusTCPFunctionCode>(pending_response.payload.function_code)) {
    case TFModbusTCPFunctionCode::ReadCoils:
    case TFModbusTCPFunctionCode::ReadDiscreteInputs:
        expected_byte_count   = (pending_transaction->data_count + 7) / 8;
        expected_frame_length = TF_MODBUS_TCP_FRAME_IN_HEADER_LENGTH
                              + offsetof(TFModbusTCPResponsePayload, coil_values)
                              + expected_byte_count;
        copy_coil_values      = true;
        break;

    case TFModbusTCPFunctionCode::ReadHoldingRegisters:
    case TFModbusTCPFunctionCode::ReadInputRegisters:
        expected_byte_count   = pending_transaction->data_count * 2;
        expected_frame_length = TF_MODBUS_TCP_FRAME_IN_HEADER_LENGTH
                              + offsetof(TFModbusTCPResponsePayload, register_values)
                              + expected_byte_count;
        copy_register_values  = true;
        break;

    case TFModbusTCPFunctionCode::WriteSingleCoil:
        expected_frame_length = TF_MODBUS_TCP_FRAME_IN_HEADER_LENGTH
                              + tf_network_endof(TFModbusTCPResponsePayload, data_value);
        check_start_address   = true;
        check_data_value      = true;
        expected_data_value   = static_cast<uint8_t *>(pending_transaction->buffer)[0] != 0 ? 0xFF00 : 0x0000;
        break;

    case TFModbusTCPFunctionCode::WriteSingleRegister:
        expected_frame_length = TF_MODBUS_TCP_FRAME_IN_HEADER_LENGTH
                              + tf_network_endof(TFModbusTCPResponsePayload, data_value);
        check_start_address   = true;
        check_data_value      = true;

        if (register_byte_order == TFModbusTCPByteOrder::Host) {
            expected_data_value = static_cast<uint16_t *>(pending_transaction->buffer)[0];
        }
        else { // TFModbusTCPByteOrder::Network
            expected_data_value = ntohs(static_cast<uint16_t *>(pending_transaction->buffer)[0]);
        }

        break;

    case TFModbusTCPFunctionCode::WriteMultipleCoils:
    case TFModbusTCPFunctionCode::WriteMultipleRegisters:
        expected_frame_length = TF_MODBUS_TCP_FRAME_IN_HEADER_LENGTH
                              + tf_network_endof(TFModbusTCPResponsePayload, data_count);
        check_start_address   = true;
        check_data_count      = true;
        break;

    case TFModbusTCPFunctionCode::MaskWriteRegister:
        expected_frame_length = TF_MODBUS_TCP_FRAME_IN_HEADER_LENGTH
                              + tf_network_endof(TFModbusTCPResponsePayload, or_mask);
        check_start_address   = true;
        check_and_mask        = true;
        check_or_mask         = true;

        if (register_byte_order == TFModbusTCPByteOrder::Host) {
            expected_and_mask = static_cast<uint16_t *>(pending_transaction->buffer)[0];
            expected_or_mask  = static_cast<uint16_t *>(pending_transaction->buffer)[1];
        }
        else { // TFModbusTCPByteOrder::Network
            expected_and_mask = ntohs(static_cast<uint16_t *>(pending_transaction->buffer)[0]);
            expected_or_mask  = ntohs(static_cast<uint16_t *>(pending_transaction->buffer)[1]);
        }

        break;

    default:
        snprintf(error_message, sizeof(error_message), "Unsupported function code is 0x%02x", pending_response.payload.function_code);
        reset_pending_response();
        finish_pending_transaction(TFModbusTCPClientTransactionResult::ResponseFunctionCodeNotSupported, error_message);
        return true;
    }

    if (pending_response.header.frame_length != expected_frame_length) {
        tf_network_debugfln("() frame length mismatch (frame_length=%u expected_frame_length=%u)",
                            pending_response.header.frame_length, expected_frame_length);

        snprintf(error_message, sizeof(error_message), "Actual frame length is %u, expected is %u", pending_response.header.frame_length, expected_frame_length);
        reset_pending_response();
        finish_pending_transaction(TFModbusTCPClientTransactionResult::ResponseFrameLengthMismatch, error_message);
        return true;
    }

    if (expected_byte_count > 0) {
        if (pending_response.payload.byte_count != expected_byte_count) {
            tf_network_debugfln("() byte count mismatch (pending_response.payload.byte_count=%u expected_byte_count=%u)",
                                pending_response.payload.byte_count, expected_byte_count);

            snprintf(error_message, sizeof(error_message), "Actual byte count is %u, expected is %u", pending_response.payload.byte_count, expected_byte_count);
            reset_pending_response();
            finish_pending_transaction(TFModbusTCPClientTransactionResult::ResponseByteCountMismatch, error_message);
            return true;
        }

        if (copy_coil_values && (pending_transaction->data_count % 8) != 0) {
            uint8_t last_byte    = pending_response.payload.coil_values[pending_response.payload.byte_count - 1];
            uint8_t padding_bits = last_byte & ~((1u << (pending_transaction->data_count % 8)) - 1);

            if (padding_bits != 0) {
                tf_network_debugfln("() padding bits not zero (last_byte=0x%02x padding_bits=0x%02x)",
                                    last_byte, padding_bits);

                snprintf(error_message, sizeof(error_message), "Actual padding bits are 0x%02x, expected is 0x00", padding_bits);
                reset_pending_response();
                finish_pending_transaction(TFModbusTCPClientTransactionResult::ResponsePaddingBitsNotZero, error_message);
                return true;
            }
        }

        if (pending_transaction->buffer != nullptr) {
            if (copy_coil_values) {
                memcpy(pending_transaction->buffer, pending_response.payload.coil_values, pending_response.payload.byte_count);
            }

            if (copy_register_values) {
                if (register_byte_order == TFModbusTCPByteOrder::Host) {
                    uint16_t *buffer = static_cast<uint16_t *>(pending_transaction->buffer);

                    for (size_t i = 0; i < pending_transaction->data_count; ++i) {
                        buffer[i] = ntohs(pending_response.payload.register_values[i]);
                    }
                }
                else { // TFModbusTCPByteOrder::Network
                    memcpy(pending_transaction->buffer, pending_response.payload.register_values, pending_response.payload.byte_count);
                }
            }
        }
    }

    if (check_start_address) {
        uint16_t actual_start_address = ntohs(pending_response.payload.start_address);

        if (actual_start_address != pending_transaction->start_address) {
            tf_network_debugfln("() start address mismatch (pending_response.payload.start_address=%u pending_transaction->start_address=%u)",
                                actual_start_address, pending_transaction->start_address);

            snprintf(error_message, sizeof(error_message), "Actual start address is %u, expected is %u", actual_start_address, pending_transaction->start_address);
            reset_pending_response();
            finish_pending_transaction(TFModbusTCPClientTransactionResult::ResponseStartAddressMismatch, error_message);
            return true;
        }
    }

    if (check_data_value) {
        uint16_t actual_data_value = ntohs(pending_response.payload.data_value);

        if (actual_data_value != expected_data_value) {
            tf_network_debugfln("() data value mismatch (pending_response.payload.data_value=%u expected_data_value=%u)",
                                actual_data_value, expected_data_value);

            snprintf(error_message, sizeof(error_message), "Actual data value is %u, expected is %u", actual_data_value, expected_data_value);
            reset_pending_response();
            finish_pending_transaction(TFModbusTCPClientTransactionResult::ResponseDataValueMismatch, error_message);
            return true;
        }
    }

    if (check_data_count) {
        uint16_t actual_data_count = ntohs(pending_response.payload.data_count);

        if (actual_data_count != pending_transaction->data_count) {
            tf_network_debugfln("() data count mismatch (pending_response.payload.data_count=%u pending_transaction->data_count=%u)",
                                actual_data_count, pending_transaction->data_count);

            snprintf(error_message, sizeof(error_message), "Actual data count is %u, expected is %u", actual_data_count, pending_transaction->data_count);
            reset_pending_response();
            finish_pending_transaction(TFModbusTCPClientTransactionResult::ResponseDataCountMismatch, error_message);
            return true;
        }
    }

    if (check_and_mask) {
        uint16_t actual_and_mask = ntohs(pending_response.payload.and_mask);

        if (actual_and_mask != expected_and_mask) {
            tf_network_debugfln("() AND mask mismatch (pending_response.payload.and_mask=%u expected_and_mask=%u)",
                                actual_and_mask, expected_and_mask);

            snprintf(error_message, sizeof(error_message), "Actual AND mask is %u, expected is %u", actual_and_mask, expected_and_mask);
            reset_pending_response();
            finish_pending_transaction(TFModbusTCPClientTransactionResult::ResponseAndMaskMismatch, error_message);
            return true;
        }
    }
    if (check_or_mask) {
        uint16_t actual_or_mask  = ntohs(pending_response.payload.or_mask);

        if (actual_or_mask != expected_or_mask) {
            tf_network_debugfln("() OR mask mismatch (pending_response.payload.or_mask=%u expected_or_mask=%u)",
                                actual_or_mask, expected_or_mask);

            snprintf(error_message, sizeof(error_message), "Actual OR mask is %u, expected is %u", actual_or_mask, expected_or_mask);
            reset_pending_response();
            finish_pending_transaction(TFModbusTCPClientTransactionResult::ResponseOrMaskMismatch, error_message);
            return true;
        }
    }

    reset_pending_response();
    finish_pending_transaction(TFModbusTCPClientTransactionResult::Success, nullptr);
    return true;
}

ssize_t TFModbusTCPClient::receive_response_payload(size_t length)
{
    if (length == 0) {
        return 0;
    }

    ssize_t result = recv(pending_response.payload.bytes + pending_response_payload_used, length);

    if (result < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;
        }

        int saved_errno = errno;
        char error_message[128];

        snprintf(error_message, sizeof(error_message), "%s (%d)", strerror(saved_errno), saved_errno);
        finish_pending_transaction(pending_response.header.transaction_id, TFModbusTCPClientTransactionResult::ReceiveFailed, error_message);
        disconnect(TFGenericTCPClientDisconnectReason::SocketReceiveFailed, saved_errno);
        return -1;
    }

    if (result == 0) {
        finish_pending_transaction(pending_response.header.transaction_id, TFModbusTCPClientTransactionResult::DisconnectedByPeer, nullptr);
        disconnect(TFGenericTCPClientDisconnectReason::DisconnectedByPeer, -1);
        return -1;
    }

    if (pending_transaction != nullptr && pending_transaction_recvs < UINT32_MAX) {
        ++pending_transaction_recvs;
    }

    pending_response_payload_used += result;
    return result;
}

void TFModbusTCPClient::finish_pending_transaction(uint16_t transaction_id, TFModbusTCPClientTransactionResult result, const char *error_message)
{
    if (pending_transaction != nullptr && pending_transaction_id == transaction_id) {
        finish_pending_transaction(result, error_message);
    }
}

void TFModbusTCPClient::finish_pending_transaction(TFModbusTCPClientTransactionResult result, const char *error_message)
{
    if (pending_transaction != nullptr) {
        tf_network_debugfln("(result=%s, error_message=%s) finish after %zu ticks, %zu recvs, %zu ms",
                            get_tf_modbus_tcp_client_transaction_result_name(result),
                            TFNetwork::printf_safe(error_message),
                            pending_transaction_ticks,
                            pending_transaction_recvs,
                            (now_us() - pending_transaction_since).to<millis_t>().as<size_t>());

        TFModbusTCPClientTransactionCallback callback = std::move(pending_transaction->callback);
        pending_transaction->callback = nullptr;

        delete pending_transaction;
        pending_transaction          = nullptr;
        pending_transaction_id       = 0;
        pending_transaction_deadline = 0_s;

        callback(result, error_message);
    }
}

void TFModbusTCPClient::finish_all_transactions(TFModbusTCPClientTransactionResult result, const char *error_message)
{
    finish_pending_transaction(result, error_message);

    TFModbusTCPClientTransaction *scheduled_transaction = scheduled_transaction_head;
    scheduled_transaction_head = nullptr;

    while (scheduled_transaction != nullptr) {
        TFModbusTCPClientTransactionCallback callback = std::move(scheduled_transaction->callback);
        scheduled_transaction->callback = nullptr;

        TFModbusTCPClientTransaction *scheduled_transaction_next = scheduled_transaction->next;

        delete scheduled_transaction;
        scheduled_transaction = scheduled_transaction_next;

        callback(result, error_message);
    }
}

void TFModbusTCPClient::check_pending_transaction_timeout()
{
    if (pending_transaction != nullptr && deadline_elapsed(pending_transaction_deadline)) {
        tf_network_debugfln("() timeout after %zu ticks, %zu recvs, %zu ms",
                            pending_transaction_ticks,
                            pending_transaction_recvs,
                            (now_us() - pending_transaction_since).to<millis_t>().as<size_t>());

        char error_message[128];
        snprintf(error_message, sizeof(error_message), "After %zu ticks, %zu recvs, %zu ms",
                 pending_transaction_ticks,
                 pending_transaction_recvs,
                 (now_us() - pending_transaction_since).to<millis_t>().as<size_t>());

        finish_pending_transaction(TFModbusTCPClientTransactionResult::Timeout, error_message);
    }
}

void TFModbusTCPClient::reset_pending_response()
{
    pending_response_header_used  = 0;
    pending_response_payload_used = 0;
}
