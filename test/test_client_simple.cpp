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

static volatile bool running = true;

static void sigint_handler(int dummy)
{
    (void)dummy;

    TFNetwork::logfln("received SIGINT");

    running = false;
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

    TFModbusTCPClient client(TFModbusTCPByteOrder::Host);

    TFNetwork::logfln("connect...");
    client.connect("localhost", 502,
    [](TFGenericTCPClientConnectResult result, int error_number) {
        TFNetwork::logfln("connect: %s / %s (%d)",
                          get_tf_generic_tcp_client_connect_result_name(result),
                          strerror(error_number),
                          error_number);
    },
    [](TFGenericTCPClientDisconnectReason reason, int error_number) {
        TFNetwork::logfln("disconnect: %s / %s (%d)",
                          get_tf_generic_tcp_client_disconnect_reason_name(reason),
                          strerror(error_number),
                          error_number);
    });

    client.tick();

    if (client.get_connection_status() != TFGenericTCPClientConnectionStatus::Disconnected) {
        TFNetwork::logfln("disconnect...");
        client.disconnect();
        client.tick();
    }

    return 0;
}
