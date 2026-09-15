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

#include <netdb.h>
#include <signal.h>
#include <TFTools/Micros.h>

#include "../src/TFNetwork.h"
#include "../src/TFModbusTCPClient.h"
#include "../src/TFModbusTCPClientPool.h"

static volatile int running = 2;

void sigint_handler(int dummy)
{
    (void)dummy;

    TFNetwork::logfln("received SIGINT");

    running = 0;
}

void TFNetwork::resolve(const char *host, TFNetworkResolveResultCallback &&callback)
{
    hostent *result = gethostbyname(host);

    if (result == nullptr) {
        callback(nullptr, h_errno);
    }
    else {
        ip_addr_t address;
        ip_addr_set_ip4_u32_val(address, ((struct in_addr *)result->h_addr)->s_addr);

        callback(&address, 0);
    }
}

int main()
{
    signal(SIGINT, sigint_handler);

    uint16_t buffer1[2] = {0, 0};
    uint16_t buffer2[2] = {0, 0};
    TFModbusTCPClientPool pool(TFModbusTCPByteOrder::Host);
    TFGenericTCPSharedClient *client_ptr1 = nullptr;
    TFGenericTCPSharedClient *client_ptr2 = nullptr;
    micros_t next_reconnect;

    TFNetwork::logfln("acquire1...");
    pool.acquire("localhost", 502, &client_ptr1,
    [&client_ptr1, &buffer1](TFGenericTCPClientConnectResult result, int error_number, TFGenericTCPSharedClient *client, TFGenericTCPClientPoolShareLevel level) {
        TFNetwork::logfln("connect1 1st: client=%p level=%s: %s / %s (%d)",
                          static_cast<void *>(client),
                          get_tf_generic_tcp_client_pool_share_level_name(level),
                          get_tf_generic_tcp_client_connect_result_name(result),
                          strerror(error_number),
                          error_number);

        client_ptr1 = client;

        if (result != TFGenericTCPClientConnectResult::Connected) {
            --running;
            return;
        }

        TFNetwork::logfln("read1... client=%p", static_cast<void *>(client));
        static_cast<TFModbusTCPSharedClient *>(client)->transact(1, TFModbusTCPFunctionCode::ReadInputRegisters, 1013, 2, buffer1, 1_s,
        [&buffer1](TFModbusTCPClientTransactionResult result, const char *error_message) {
            union {
                float f;
                uint16_t r[2];
            } c32;

            c32.r[0] = buffer1[0];
            c32.r[1] = buffer1[1];

            TFNetwork::logfln("read1: %s (%d)%s%s [%u %u -> %f]",
                              get_tf_modbus_tcp_client_transaction_result_name(result),
                              static_cast<int>(result),
                              error_message != nullptr ? " / " : "",
                              error_message != nullptr ? error_message : "",
                              c32.r[0],
                              c32.r[1],
                              static_cast<double>(c32.f));
        });
    },
    [&client_ptr1](TFGenericTCPClientDisconnectReason reason, int error_number, TFGenericTCPSharedClient *client, TFGenericTCPClientPoolShareLevel level) {
        TFNetwork::logfln("disconnect1 1st: client=%p level=%s: %s / %s (%d)",
                          static_cast<void *>(client),
                          get_tf_generic_tcp_client_pool_share_level_name(level),
                          get_tf_generic_tcp_client_disconnect_reason_name(reason),
                          strerror(error_number),
                          error_number);

        client_ptr1 = nullptr;
        --running;
    });

    TFNetwork::logfln("acquire2...");
    pool.acquire("localhost", 502, &client_ptr2,
    [&client_ptr2, &buffer2](TFGenericTCPClientConnectResult result, int error_number, TFGenericTCPSharedClient *client, TFGenericTCPClientPoolShareLevel level) {
        TFNetwork::logfln("connect2: client=%p level=%s: %s / %s (%d)",
                          static_cast<void *>(client),
                          get_tf_generic_tcp_client_pool_share_level_name(level),
                          get_tf_generic_tcp_client_connect_result_name(result),
                          strerror(error_number),
                          error_number);

        client_ptr2 = client;

        if (result != TFGenericTCPClientConnectResult::Connected) {
            --running;
            return;
        }

        TFNetwork::logfln("read2... client=%p", static_cast<void *>(client));
        static_cast<TFModbusTCPSharedClient *>(client)->transact(1, TFModbusTCPFunctionCode::ReadInputRegisters, 1013, 2, buffer2, 1_s,
        [&buffer2](TFModbusTCPClientTransactionResult result, const char *error_message) {
            union {
                float f;
                uint16_t r[2];
            } c32;

            c32.r[0] = buffer2[0];
            c32.r[1] = buffer2[1];

            TFNetwork::logfln("read2: %s (%d)%s%s [%u %u -> %f]",
                              get_tf_modbus_tcp_client_transaction_result_name(result),
                              static_cast<int>(result),
                              error_message != nullptr ? " / " : "",
                              error_message != nullptr ? error_message : "",
                              c32.r[0],
                              c32.r[1],
                              static_cast<double>(c32.f));
        });
    },
    [&client_ptr2](TFGenericTCPClientDisconnectReason reason, int error_number, TFGenericTCPSharedClient *client, TFGenericTCPClientPoolShareLevel level) {
        TFNetwork::logfln("disconnect2: client=%p level=%s: %s / %s (%d)",
                          static_cast<void *>(client),
                          get_tf_generic_tcp_client_pool_share_level_name(level),
                          get_tf_generic_tcp_client_disconnect_reason_name(reason),
                          strerror(error_number),
                          error_number);

        client_ptr2 = nullptr;
        --running;
    });

    next_reconnect = calculate_deadline(5_s);

    while (running > 0) {
        if (client_ptr1 != nullptr && next_reconnect >= 0_s && deadline_elapsed(next_reconnect)) {
            next_reconnect = -1_s;

            TFNetwork::logfln("release1...");
            pool.release(client_ptr1);
            client_ptr1 = nullptr;

            TFNetwork::logfln("reacquire1...");
            pool.acquire("localhost", 502, &client_ptr1,
            [&client_ptr1, &buffer1](TFGenericTCPClientConnectResult result, int error_number, TFGenericTCPSharedClient *client, TFGenericTCPClientPoolShareLevel level) {
                TFNetwork::logfln("connect1 2nd: client=%p level=%s: %s / %s (%d)",
                                  static_cast<void *>(client),
                                  get_tf_generic_tcp_client_pool_share_level_name(level),
                                  get_tf_generic_tcp_client_connect_result_name(result),
                                  strerror(error_number),
                                  error_number);

                client_ptr1 = client;
            },
            [&client_ptr1](TFGenericTCPClientDisconnectReason reason, int error_number, TFGenericTCPSharedClient *client, TFGenericTCPClientPoolShareLevel level) {
                TFNetwork::logfln("disconnect1 2nd: client=%p level=%s: %s / %s (%d)",
                                  static_cast<void *>(client),
                                  get_tf_generic_tcp_client_pool_share_level_name(level),
                                  get_tf_generic_tcp_client_disconnect_reason_name(reason),
                                  strerror(error_number),
                                  error_number);

                client_ptr1 = nullptr;
            });
        }

        pool.tick();
        usleep(100);
    }

    if (client_ptr1 != nullptr) {
        TFNetwork::logfln("release1 client=%p", static_cast<void *>(client_ptr1));
        pool.release(client_ptr1);
    }

    if (client_ptr2 != nullptr) {
        TFNetwork::logfln("release2 client=%p", static_cast<void *>(client_ptr2));
        pool.release(client_ptr2);
    }

    pool.tick();

    return 0;
}
