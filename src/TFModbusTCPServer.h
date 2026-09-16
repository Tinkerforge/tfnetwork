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

#include <stddef.h>
#include <functional>
#include <lwip/ip_addr.h>
#include <TFTools/Micros.h>

#include "TFNetwork.h"
#include "TFModbusTCPCommon.h"

// configuration
#ifndef TF_MODBUS_TCP_SERVER_MAX_CLIENT_COUNT
#define TF_MODBUS_TCP_SERVER_MAX_CLIENT_COUNT    8
#endif

#ifndef TF_MODBUS_TCP_SERVER_MIN_DISPLACE_DELAY
#define TF_MODBUS_TCP_SERVER_MIN_DISPLACE_DELAY  30_s
#endif

#ifndef TF_MODBUS_TCP_SERVER_MAX_IDLE_DURATION
#define TF_MODBUS_TCP_SERVER_MAX_IDLE_DURATION   120_min
#endif

#ifndef TF_MODBUS_TCP_SERVER_IDLE_CHECK_INTERVAL
#define TF_MODBUS_TCP_SERVER_IDLE_CHECK_INTERVAL 1_s
#endif

#ifndef TF_MODBUS_TCP_SERVER_MAX_SEND_TRIES
#define TF_MODBUS_TCP_SERVER_MAX_SEND_TRIES      10
#endif

enum class TFModbusTCPServerDisconnectReason
{
    NoFreeClient,
    SocketReceiveFailed, // errno
    SocketSendFailed,    // errno
    DisconnectedByPeer,
    ProtocolError,
    Displaced,
    Idle,
    ServerStopped,
};

const char *get_tf_modbus_tcp_server_client_disconnect_reason_name(TFModbusTCPServerDisconnectReason reason);

typedef std::function<void(uint64_t connection_id, const ip_addr_t *peer_address, uint16_t port)> TFModbusTCPServerConnectCallback;

typedef std::function<void(uint64_t connection_id, const ip_addr_t *peer_address, uint16_t port, TFModbusTCPServerDisconnectReason reason, int error_number)> TFModbusTCPServerDisconnectCallback;

typedef std::function<TFModbusTCPExceptionCode(uint64_t connection_id,
                                               uint8_t unit_id,
                                               TFModbusTCPFunctionCode function_code,
                                               uint16_t start_address,
                                               uint16_t data_count,
                                               void *data_values)> TFModbusTCPServerRequestCallback;

struct TFModbusTCPServerClientNode
{
    TFModbusTCPServerClientNode *next = nullptr;
};

struct TFModbusTCPServerClient : public TFModbusTCPServerClientNode
{
    uint64_t connection_id;
    int socket_fd;
    ip_addr_t peer_address;
    uint16_t port;
    micros_t last_alive;
    TFModbusTCPRequest pending_request;
    size_t pending_request_header_used;
    bool pending_request_header_checked;
    size_t pending_request_payload_used;
    TFModbusTCPResponse response;
};

enum class TFModbusTCPServerTransferDirection
{
    Send,
    Receive,
};

const char *get_tf_modbus_tcp_server_transfer_direction_name(TFModbusTCPServerTransferDirection direction);

typedef std::function<void(TFModbusTCPServerTransferDirection direction, uint64_t connection_id, const uint8_t *buffer, size_t length)> TFModbusTCPServerTransferCallback;

struct TFModbusTCPServerTransferHook;

class TFModbusTCPServer final
{
public:
    TFModbusTCPServer(TFModbusTCPByteOrder register_byte_order_) : register_byte_order(register_byte_order_) {}

    TFModbusTCPServer(TFModbusTCPServer const &other) = delete;
    TFModbusTCPServer &operator=(TFModbusTCPServer const &other) = delete;

    bool start(ip_addr_t * bind_address, uint16_t port,
               TFModbusTCPServerConnectCallback &&connect_callback,
               TFModbusTCPServerDisconnectCallback &&disconnect_callback,
               TFModbusTCPServerRequestCallback &&request_callback); // non-reentrant
    bool stop(); // non-reentrant
    void tick(); // non-reentrant

    TFModbusTCPServerTransferHook *add_transfer_hook(TFModbusTCPServerTransferCallback &&callback);
    bool remove_transfer_hook(TFModbusTCPServerTransferHook *hook);

private:
    void disconnect(TFModbusTCPServerClient *client, TFModbusTCPServerDisconnectReason reason, int error_number);
    bool send_response(TFModbusTCPServerClient *client);

    TFModbusTCPByteOrder register_byte_order;
    const char *non_reentrant   = nullptr;
    int server_fd               = -1;
    micros_t last_idle_check    = 0_s;
    uint64_t next_connection_id = 0;
    TFModbusTCPServerConnectCallback connect_callback;
    TFModbusTCPServerDisconnectCallback disconnect_callback;
    TFModbusTCPServerRequestCallback request_callback;
    TFModbusTCPServerClientNode client_sentinel;
    TFModbusTCPServerTransferHook *transfer_hook_head = nullptr;
};
