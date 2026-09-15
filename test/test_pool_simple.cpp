/* TFNetwork
 * Copyright (C) 2026 Matthias Bolte <matthias@tinkerforge.com>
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

#include "../src/TFNetwork.h"
#include "../src/TFModbusTCPClient.h"
#include "../src/TFModbusTCPClientPool.h"

static volatile int running = 2;

static void sigint_handler(int dummy)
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

    TFModbusTCPClientPool pool(TFModbusTCPByteOrder::Host);
    TFGenericTCPSharedClient *shared_client = nullptr;

    TFNetwork::logfln("acquire...");
    pool.acquire("localhost", 502, &shared_client,
    [&shared_client](TFGenericTCPClientConnectResult result, int error_number, TFGenericTCPSharedClient *shared_client_, TFGenericTCPClientPoolShareLevel level) {
        TFNetwork::logfln("connect: shared_client=%p level=%s: %s / %s (%d)",
                          static_cast<void *>(shared_client_),
                          get_tf_generic_tcp_client_pool_share_level_name(level),
                          get_tf_generic_tcp_client_connect_result_name(result),
                          strerror(error_number),
                          error_number);

        shared_client = shared_client_;
    },
    [&shared_client](TFGenericTCPClientDisconnectReason reason, int error_number, TFGenericTCPSharedClient *shared_client_, TFGenericTCPClientPoolShareLevel level) {
        TFNetwork::logfln("disconnect: shared_client=%p level=%s: %s / %s (%d)",
                          static_cast<void *>(shared_client_),
                          get_tf_generic_tcp_client_pool_share_level_name(level),
                          get_tf_generic_tcp_client_disconnect_reason_name(reason),
                          strerror(error_number),
                          error_number);

        shared_client = nullptr;
    });

    pool.tick();

    TFNetwork::logfln("release...");
    pool.release(shared_client);
    pool.tick();

    return 0;
}
