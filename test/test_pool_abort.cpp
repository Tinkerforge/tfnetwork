/* TFNetwork
 * Copyright (C) 2026 Olaf Lüke <olaf@tinkerforge.com>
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

#include <cassert>

#include "../src/TFModbusTCPClientPool.h"

void TFNetwork::resolve(const char *, TFNetworkResolveResultCallback &&)
{
    // All connections are cancelled before the first tick. No server is needed.
    TFNetwork::abort("Unexpected DNS lookup");
}

static void test_abort(bool shared, bool force)
{
    TFModbusTCPClientPool pool(TFModbusTCPByteOrder::Host);
    TFGenericTCPSharedClient *clients[2] = {};
    size_t callback_count = 0;
    const size_t client_count = shared ? 2 : 1;

    // Reacquire both before and after tick() deletes the released slot.
    for (size_t cycle = 0; cycle < 3; ++cycle) {
        for (size_t i = 0; i < client_count; ++i) {
            assert(clients[i] == nullptr);

            pool.acquire("localhost", 502, &clients[i],
            [&, i](TFGenericTCPClientConnectResult result, int, TFGenericTCPSharedClient *client, TFGenericTCPClientPoolShareLevel) {
                assert(result == TFGenericTCPClientConnectResult::AbortRequested);
                assert(client == nullptr);
                clients[i] = client;
                ++callback_count;
            },
            [](TFGenericTCPClientDisconnectReason, int, TFGenericTCPSharedClient *, TFGenericTCPClientPoolShareLevel) {
                TFNetwork::abort("Pending connection must not report a disconnect");
            });

            assert(clients[i] != nullptr);
            assert(clients[i]->get_connection_status() == TFGenericTCPClientConnectionStatus::InProgress);
        }

        TFGenericTCPClientDisconnectResult result = pool.release(clients[0], force);
        assert(result == TFGenericTCPClientDisconnectResult::Disconnected);
        assert(clients[0] == nullptr);

        if (shared && !force) {
            assert(clients[1] != nullptr);
            assert(clients[1]->get_connection_status() == TFGenericTCPClientConnectionStatus::InProgress);
            result = pool.release(clients[1]);
            assert(result == TFGenericTCPClientDisconnectResult::Disconnected);
        }

        assert(clients[1] == nullptr);
        assert(callback_count == (cycle + 1) * client_count);

        if (cycle > 0) {
            pool.tick();
        }
    }
}

int main()
{
    test_abort(false, false);
    test_abort(true, false);
    test_abort(true, true);

    return 0;
}
