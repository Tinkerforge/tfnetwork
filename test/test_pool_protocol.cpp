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

// Self-checking test for TFModbusTCPClientPool with live connections. The
// pool connects to fake servers that run in-process on OS-assigned loopback
// ports and answer with raw frames over plain sockets. Exits with 0 if all
// checks passed, 1 otherwise.
//
// Usage: ./test_pool_protocol

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <deque>
#include <functional>
#include <initializer_list>
#include <string>
#include <vector>
#include <TFTools/Micros.h>

#include "../src/TFNetwork.h"
#include "../src/TFModbusTCPClient.h"
#include "../src/TFModbusTCPClientPool.h"

using FC = TFModbusTCPFunctionCode;
using TR = TFModbusTCPClientTransactionResult;
using CR = TFGenericTCPClientConnectResult;
using DR = TFGenericTCPClientDisconnectReason;
using DRes = TFGenericTCPClientDisconnectResult;
using Level = TFGenericTCPClientPoolShareLevel;
using Bytes = std::vector<uint8_t>;

static int check_count = 0;
static int failure_count = 0;

#define CHECK(...) check((__VA_ARGS__), #__VA_ARGS__, __LINE__)
#define ROUND_TRIP(...) round_trip(__LINE__, __VA_ARGS__)

static bool check(bool condition, const char *expression, int line)
{
    ++check_count;

    if (!condition) {
        ++failure_count;
        printf("FAIL line %d: %s\n", line, expression);
    }

    return condition;
}

static std::string hex(const Bytes &bytes)
{
    std::string result;
    char buffer[4];

    for (uint8_t byte : bytes) {
        snprintf(buffer, sizeof(buffer), "%02X ", byte);
        result += buffer;
    }

    return result;
}

static Bytes u16(uint16_t value)
{
    return {static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value & 0xFF)};
}

static Bytes cat(std::initializer_list<Bytes> parts)
{
    Bytes result;

    for (const Bytes &part : parts) {
        result.insert(result.end(), part.begin(), part.end());
    }

    return result;
}

static Bytes frame(uint16_t transaction_id, uint8_t unit_id, const Bytes &pdu)
{
    return cat({u16(transaction_id), u16(0), u16(static_cast<uint16_t>(1 + pdu.size())), {unit_id}, pdu});
}

// Only resolves dotted IPv4 addresses, everything else fails
void TFNetwork::resolve(const char *host, TFNetworkResolveResultCallback &&callback)
{
    struct in_addr in;

    if (inet_pton(AF_INET, host, &in) != 1) {
        callback(nullptr, EINVAL);
        return;
    }

    ip_addr_t address;
    ip_addr_set_ip4_u32_val(address, in.s_addr);

    callback(&address, 0);
}

// Binds to an OS-assigned loopback port. Without listen() connections to it
// are refused
class Socket
{
public:
    Socket(bool listening)
    {
        fd = socket(AF_INET, SOCK_STREAM, 0);

        struct sockaddr_in addr;
        socklen_t addr_len = sizeof(addr);
        memset(&addr, 0, sizeof(addr));

        addr.sin_family      = AF_INET;
        addr.sin_port        = 0;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

        if (fd < 0
         || bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) < 0
         || getsockname(fd, reinterpret_cast<struct sockaddr *>(&addr), &addr_len) < 0
         || (listening && listen(fd, 5) < 0)
         || fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK) < 0) {
            TFNetwork::abortf<128>("could not bind loopback socket: %s", strerror(errno));
        }

        port = ntohs(addr.sin_port);
    }

    ~Socket()
    {
        close(fd);
    }

    Socket(Socket const &other) = delete;
    Socket &operator=(Socket const &other) = delete;

    int fd;
    uint16_t port;
};

// Server side of an accepted connection
struct Peer
{
    int fd;
    uint16_t local_port;
    Bytes rx;
    bool closed = false;
};

struct Share
{
    TFModbusTCPSharedClient *modbus() const { return static_cast<TFModbusTCPSharedClient *>(client); }

    TFGenericTCPSharedClient *client = nullptr;
    std::vector<CR> connect_results;
    std::vector<int> connect_errors;
    std::vector<Level> connect_levels;
    std::vector<DR> disconnect_reasons;
    std::vector<Level> disconnect_levels;
};

struct Result
{
    size_t count = 0;
    TR result = TR::Success;
};

class Fixture
{
public:
    Fixture() : pool(TFModbusTCPByteOrder::Host), server_a(true), server_b(true) {}

    // Releases all remaining shares and lets the pool delete its slots, the
    // pool itself doesn't free them on destruction
    ~Fixture()
    {
        for (Share &share : shares) {
            if (share.client != nullptr) {
                pool.release(share.client);
            }
        }

        pool.tick();

        for (Peer &peer : peers) {
            if (peer.fd >= 0) {
                close(peer.fd);
            }
        }
    }

    Share &share()
    {
        shares.emplace_back();
        return shares.back();
    }

    void acquire(Share &share, const char *host, uint16_t port)
    {
        pool.acquire(host, port, &share.client,
        [&share](CR result, int error_number, TFGenericTCPSharedClient *client, Level level) {
            share.client = client;
            share.connect_results.push_back(result);
            share.connect_errors.push_back(error_number);
            share.connect_levels.push_back(level);
        },
        [&share](DR reason, int, TFGenericTCPSharedClient *, Level level) {
            share.client = nullptr;
            share.disconnect_reasons.push_back(reason);
            share.disconnect_levels.push_back(level);
        });
    }

    Result &transact(Share &share, uint16_t start_address, uint16_t *value)
    {
        results.emplace_back();
        Result &result = results.back();

        share.modbus()->transact(1, FC::ReadHoldingRegisters, start_address, 1, value, 1_s,
        [&result](TR transaction_result, const char *) {
            ++result.count;
            result.result = transaction_result;
        });

        return result;
    }

    void poll()
    {
        pool.tick();

        for (Socket *server : {&server_a, &server_b}) {
            int fd;

            while ((fd = accept(server->fd, nullptr, nullptr)) >= 0) {
                peers.push_back(Peer{fd, server->port, {}, false});
            }
        }

        for (Peer &peer : peers) {
            while (peer.fd >= 0 && !peer.closed) {
                uint8_t buffer[512];
                ssize_t result = recv(peer.fd, buffer, sizeof(buffer), MSG_DONTWAIT);

                if (result > 0) {
                    peer.rx.insert(peer.rx.end(), buffer, buffer + result);
                }
                else if (result == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
                    peer.closed = true;
                }
                else {
                    break;
                }
            }
        }
    }

    void pump(micros_t duration)
    {
        micros_t deadline = calculate_deadline(duration);

        while (!deadline_elapsed(deadline)) {
            poll();
            usleep(100);
        }
    }

    // The condition may consume data, so it is not evaluated again after it was met
    bool wait(const std::function<bool()> &condition, micros_t timeout = 1_s)
    {
        micros_t deadline = calculate_deadline(timeout);

        while (!condition()) {
            if (deadline_elapsed(deadline)) {
                return false;
            }

            poll();
            usleep(100);
        }

        return true;
    }

    bool wait_connected(std::initializer_list<Share *> waiting_shares)
    {
        return wait([&]() {
            for (Share *share : waiting_shares) {
                if (share->connect_results.empty()) {
                    return false;
                }
            }

            return true;
        });
    }

    // Receives one complete MBAP frame sent by the pool on this peer
    bool receive_request(Peer &peer, Bytes &request)
    {
        return wait([&]() {
            if (peer.rx.size() < 6) {
                return false;
            }

            size_t total = 6 + ((peer.rx[4] << 8) | peer.rx[5]);

            if (peer.rx.size() < total) {
                return false;
            }

            request.assign(peer.rx.begin(), peer.rx.begin() + total);
            peer.rx.erase(peer.rx.begin(), peer.rx.begin() + total);
            return true;
        });
    }

    void respond(Peer &peer, const Bytes &bytes)
    {
        if (send(peer.fd, bytes.data(), bytes.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(bytes.size())) {
            TFNetwork::abortf<128>("send() failed: %s", strerror(errno));
        }
    }

    void close_peer(Peer &peer)
    {
        close(peer.fd);
        peer.fd = -1;
    }

    TFModbusTCPClientPool pool;
    Socket server_a;
    Socket server_b;
    std::deque<Share> shares;   // deque keeps references stable
    std::deque<Peer> peers;
    std::deque<Result> results;
};

// Sends a read request through the share and expects it to arrive on the peer
static void round_trip(int line, Fixture &f, Share &share, Peer &peer, uint16_t start_address, uint16_t value)
{
    int previous_failure_count = failure_count;
    uint16_t buffer = 0;

    if (!check(share.client != nullptr, "share.client != nullptr", line)) {
        return;
    }

    Result &result = f.transact(share, start_address, &buffer);
    Bytes request;

    if (check(f.receive_request(peer, request), "f.receive_request(peer, request)", line)) {
        uint16_t transaction_id = static_cast<uint16_t>((request[0] << 8) | request[1]);
        Bytes expected = frame(transaction_id, 1, cat({{0x03}, u16(start_address), u16(1)}));

        if (!check(request == expected, "request == expected", line)) {
            printf("  expected: %s\n  actual:   %s\n", hex(expected).c_str(), hex(request).c_str());
        }

        f.respond(peer, frame(transaction_id, 1, cat({{0x03, 0x02}, u16(value)})));
    }

    check(f.wait([&]() { return result.count > 0; }), "result.count > 0", line);
    check(result.count == 1 && result.result == TR::Success, "result == Success", line);
    check(buffer == value, "buffer == value", line);

    if (failure_count != previous_failure_count) {
        printf("  in round trip with start_address=%u\n", start_address);
    }
}

static void test_shared_connection()
{
    Fixture f;
    Share &a = f.share();
    Share &b = f.share();

    // Both shares are handed out immediately and connect together
    f.acquire(a, "127.0.0.1", f.server_a.port);
    f.acquire(b, "127.0.0.1", f.server_a.port);

    CHECK(a.client != nullptr && b.client != nullptr && a.client != b.client);
    CHECK(a.connect_results.empty() && b.connect_results.empty());
    CHECK(a.client->get_connection_status() == TFGenericTCPClientConnectionStatus::InProgress);

    if (!CHECK(f.wait_connected({&a, &b}))) {
        return;
    }

    CHECK(a.connect_results == std::vector<CR>{CR::Connected});
    CHECK(a.connect_levels == std::vector<Level>{Level::Primary});
    CHECK(b.connect_results == std::vector<CR>{CR::Connected});
    CHECK(b.connect_levels == std::vector<Level>{Level::Secondary});
    CHECK(a.client != nullptr && a.client->get_connection_status() == TFGenericTCPClientConnectionStatus::Connected);

    f.pump(50_ms);

    if (!CHECK(f.peers.size() == 1)) {
        return;
    }

    Peer &peer = f.peers[0];

    // A share acquired for an established connection is reported synchronously
    Share &c = f.share();
    f.acquire(c, "127.0.0.1", f.server_a.port);

    CHECK(c.connect_results == std::vector<CR>{CR::Connected});
    CHECK(c.connect_levels == std::vector<Level>{Level::Secondary});
    CHECK(c.client != nullptr && c.client != a.client && c.client != b.client);

    // All shares use the one connection
    ROUND_TRIP(f, a, peer, 10, 0x1111);
    ROUND_TRIP(f, b, peer, 20, 0x2222);
    ROUND_TRIP(f, c, peer, 30, 0x3333);

    f.pump(20_ms);
    CHECK(f.peers.size() == 1);

    // Releasing one share keeps the connection for the others
    CHECK(f.pool.release(a.client) == DRes::Disconnected);
    CHECK(a.client == nullptr);
    CHECK(a.disconnect_reasons == std::vector<DR>{DR::Requested});
    CHECK(a.disconnect_levels == std::vector<Level>{Level::Secondary});
    CHECK(b.disconnect_reasons.empty() && c.disconnect_reasons.empty());

    ROUND_TRIP(f, b, peer, 21, 0x2121);
    CHECK(!peer.closed);

    // A forced release disconnects all remaining shares and closes the connection
    CHECK(f.pool.release(b.client, true) == DRes::Disconnected);
    CHECK(b.client == nullptr && c.client == nullptr);
    CHECK(b.disconnect_reasons == std::vector<DR>{DR::Requested});
    CHECK(b.disconnect_levels == std::vector<Level>{Level::Secondary});
    CHECK(c.disconnect_reasons == std::vector<DR>{DR::Forced});
    CHECK(c.disconnect_levels == std::vector<Level>{Level::Primary});
    CHECK(f.wait([&]() { return peer.closed; }));

    // A new share opens a new connection
    Share &d = f.share();
    f.acquire(d, "127.0.0.1", f.server_a.port);

    if (CHECK(f.wait_connected({&d}))) {
        CHECK(d.connect_results == std::vector<CR>{CR::Connected});
        CHECK(d.connect_levels == std::vector<Level>{Level::Primary});
        CHECK(f.wait([&]() { return f.peers.size() == 2; }));

        if (f.peers.size() == 2) {
            ROUND_TRIP(f, d, f.peers[1], 40, 0x4444);
        }
    }

    // Releasing the last share closes the connection
    CHECK(f.pool.release(d.client) == DRes::Disconnected);
    CHECK(d.disconnect_reasons == std::vector<DR>{DR::Requested});
    CHECK(d.disconnect_levels == std::vector<Level>{Level::Primary});
    CHECK(f.peers.size() == 2 && f.wait([&]() { return f.peers[1].closed; }));
}

static void test_separate_connections()
{
    Fixture f;
    Share &a = f.share();
    Share &b = f.share();

    f.acquire(a, "127.0.0.1", f.server_a.port);
    f.acquire(b, "127.0.0.1", f.server_b.port);

    if (!CHECK(f.wait_connected({&a, &b}))) {
        return;
    }

    CHECK(a.connect_results == std::vector<CR>{CR::Connected});
    CHECK(a.connect_levels == std::vector<Level>{Level::Primary});
    CHECK(b.connect_results == std::vector<CR>{CR::Connected});
    CHECK(b.connect_levels == std::vector<Level>{Level::Primary});

    if (!CHECK(f.wait([&]() { return f.peers.size() == 2; }))) {
        return;
    }

    Peer &peer_a = f.peers[0].local_port == f.server_a.port ? f.peers[0] : f.peers[1];
    Peer &peer_b = f.peers[0].local_port == f.server_b.port ? f.peers[0] : f.peers[1];

    CHECK(&peer_a != &peer_b);

    // Each share talks to its own server
    ROUND_TRIP(f, b, peer_b, 2, 0xBBBB);
    ROUND_TRIP(f, a, peer_a, 1, 0xAAAA);
    CHECK(peer_a.rx.empty() && peer_b.rx.empty());

    // Releasing one connection doesn't affect the other
    f.pool.release(a.client);
    CHECK(f.wait([&]() { return peer_a.closed; }));
    CHECK(!peer_b.closed);
    CHECK(b.disconnect_reasons.empty());

    ROUND_TRIP(f, b, peer_b, 3, 0xBEEF);
}

static void test_peer_disconnect()
{
    Fixture f;
    Share &a = f.share();
    Share &b = f.share();

    f.acquire(a, "127.0.0.1", f.server_a.port);
    f.acquire(b, "127.0.0.1", f.server_a.port);

    if (!CHECK(f.wait_connected({&a, &b})) || !CHECK(f.wait([&]() { return f.peers.size() == 1; }))) {
        return;
    }

    Peer &peer = f.peers[0];
    uint16_t buffer_a = 0;
    uint16_t buffer_b = 0;
    Bytes request;

    Result &pending = f.transact(a, 1, &buffer_a);
    CHECK(f.receive_request(peer, request));
    Result &scheduled = f.transact(b, 2, &buffer_b);

    f.close_peer(peer);

    // Every share is notified and released, all transactions are aborted
    CHECK(f.wait([&]() { return !a.disconnect_reasons.empty() && !b.disconnect_reasons.empty(); }));
    CHECK(a.disconnect_reasons == std::vector<DR>{DR::DisconnectedByPeer});
    CHECK(b.disconnect_reasons == std::vector<DR>{DR::DisconnectedByPeer});
    CHECK(a.client == nullptr && b.client == nullptr);
    CHECK(pending.count == 1 && pending.result == TR::Aborted);
    CHECK(scheduled.count == 1 && scheduled.result == TR::Aborted);

    // The pool reconnects for a new share
    Share &c = f.share();
    f.acquire(c, "127.0.0.1", f.server_a.port);

    if (CHECK(f.wait_connected({&c}))) {
        CHECK(c.connect_results == std::vector<CR>{CR::Connected});
        CHECK(c.connect_levels == std::vector<Level>{Level::Primary});
        CHECK(f.wait([&]() { return f.peers.size() == 2; }));

        if (f.peers.size() == 2) {
            ROUND_TRIP(f, c, f.peers[1], 3, 0x3333);
        }
    }
}

static void test_connect_failure()
{
    Fixture f;
    Socket refusing(false);
    Share &a = f.share();
    Share &b = f.share();

    f.acquire(a, "127.0.0.1", refusing.port);
    f.acquire(b, "127.0.0.1", refusing.port);

    if (!CHECK(f.wait_connected({&a, &b}))) {
        return;
    }

    // All waiting shares get the failure and are released, no disconnect is reported
    for (Share *share : {&a, &b}) {
        CHECK(share->connect_results.size() == 1);
        CHECK(share->connect_results[0] == CR::SocketConnectFailed || share->connect_results[0] == CR::SocketConnectAsyncFailed);
        CHECK(share->connect_errors == std::vector<int>{ECONNREFUSED});
        CHECK(share->client == nullptr);
        CHECK(share->disconnect_reasons.empty());
    }

    CHECK(a.connect_levels == std::vector<Level>{Level::Primary});
    CHECK(b.connect_levels == std::vector<Level>{Level::Secondary});

    // Resolve failure
    Share &c = f.share();
    f.acquire(c, "unresolvable.invalid", f.server_a.port);

    if (CHECK(f.wait_connected({&c}))) {
        CHECK(c.connect_results == std::vector<CR>{CR::ResolveFailed});
        CHECK(c.connect_errors == std::vector<int>{EINVAL});
        CHECK(c.client == nullptr);
    }

    // The pool is still usable
    Share &d = f.share();
    f.acquire(d, "127.0.0.1", f.server_a.port);

    if (CHECK(f.wait_connected({&d}))) {
        CHECK(d.connect_results == std::vector<CR>{CR::Connected});
        CHECK(f.wait([&]() { return f.peers.size() == 1; }));

        if (f.peers.size() == 1) {
            ROUND_TRIP(f, d, f.peers[0], 4, 0x4444);
        }
    }
}

static void test_invalid_arguments()
{
    Fixture f;
    Share &share = f.share();

    for (const char *host : {static_cast<const char *>(nullptr), ""}) {
        f.acquire(share, host, f.server_a.port);
    }

    f.acquire(share, "127.0.0.1", 0);

    CHECK(share.connect_results == (std::vector<CR>{CR::InvalidArgument, CR::InvalidArgument, CR::InvalidArgument}));
    CHECK(share.connect_levels == (std::vector<Level>{Level::Undefined, Level::Undefined, Level::Undefined}));
    CHECK(share.client == nullptr);

    // The client pointer has to be null, so that an acquired share isn't overwritten
    TFGenericTCPSharedClient *used = reinterpret_cast<TFGenericTCPSharedClient *>(&share);
    std::vector<CR> results;

    f.pool.acquire("127.0.0.1", f.server_a.port, &used,
    [&results](CR result, int, TFGenericTCPSharedClient *, Level) {
        results.push_back(result);
    },
    [](DR, int, TFGenericTCPSharedClient *, Level) {});

    CHECK(used == reinterpret_cast<TFGenericTCPSharedClient *>(&share));

    // The disconnect callback is required
    TFGenericTCPSharedClient *client = nullptr;

    f.pool.acquire("127.0.0.1", f.server_a.port, &client,
    [&results](CR result, int, TFGenericTCPSharedClient *, Level) {
        results.push_back(result);
    },
    nullptr);

    CHECK(results == (std::vector<CR>{CR::InvalidArgument, CR::InvalidArgument}));
    CHECK(client == nullptr);

    // Without a connect callback nothing happens
    f.pool.acquire("127.0.0.1", f.server_a.port, &client, nullptr, [](DR, int, TFGenericTCPSharedClient *, Level) {});
    CHECK(client == nullptr);

    f.pump(50_ms);
    CHECK(f.peers.empty());

    // Releasing an unknown client
    CHECK(f.pool.release(used) == DRes::NotConnected);
}

static void test_limits()
{
    // Slot limit, the shares are released before the first tick, so no connection is attempted
    {
        Fixture f;
        std::vector<Share *> slot_shares;

        for (size_t i = 0; i < TF_GENERIC_TCP_CLIENT_POOL_MAX_SLOT_COUNT; ++i) {
            slot_shares.push_back(&f.share());
            f.acquire(*slot_shares.back(), "127.0.0.1", static_cast<uint16_t>(1 + i));
            CHECK(slot_shares.back()->client != nullptr);
        }

        Share &extra = f.share();
        f.acquire(extra, "127.0.0.1", static_cast<uint16_t>(1 + TF_GENERIC_TCP_CLIENT_POOL_MAX_SLOT_COUNT));

        CHECK(extra.connect_results == std::vector<CR>{CR::NoFreePoolSlot});
        CHECK(extra.connect_levels == std::vector<Level>{Level::Undefined});
        CHECK(extra.client == nullptr);

        // A share for an existing slot doesn't need a free slot
        Share &shared = f.share();
        f.acquire(shared, "127.0.0.1", 1);
        CHECK(shared.client != nullptr && shared.connect_results.empty());

        for (Share *share : slot_shares) {
            CHECK(f.pool.release(share->client) == DRes::Disconnected);
            CHECK(share->connect_results == std::vector<CR>{CR::AbortRequested});
            CHECK(share->client == nullptr);
        }

        f.pool.release(shared.client);
        CHECK(shared.connect_results == std::vector<CR>{CR::AbortRequested});
    }

    // Share limit
    {
        Fixture f;
        std::vector<Share *> slot_shares;

        for (size_t i = 0; i < TF_GENERIC_TCP_CLIENT_POOL_MAX_SHARE_COUNT; ++i) {
            slot_shares.push_back(&f.share());
            f.acquire(*slot_shares.back(), "127.0.0.1", f.server_a.port);
            CHECK(slot_shares.back()->client != nullptr);
        }

        Share &extra = f.share();
        f.acquire(extra, "127.0.0.1", f.server_a.port);

        CHECK(extra.connect_results == std::vector<CR>{CR::NoFreePoolShare});
        CHECK(extra.connect_levels == std::vector<Level>{Level::Undefined});
        CHECK(extra.client == nullptr);

        // All shares connect together over one connection
        CHECK(f.wait([&]() { return slot_shares.back()->connect_results.size() == 1; }));
        f.pump(20_ms);

        for (Share *share : slot_shares) {
            CHECK(share->connect_results == std::vector<CR>{CR::Connected});
        }

        CHECK(f.peers.size() == 1);
    }
}

static void run(const char *name, void (*test)())
{
    int previous_failure_count = failure_count;

    printf("TEST %s\n", name);

    test();

    printf("%s %s\n", failure_count == previous_failure_count ? "PASS" : "FAIL", name);
}

#define RUN(test) run(#test, test)

int main()
{
    signal(SIGPIPE, SIG_IGN);

    RUN(test_shared_connection);
    RUN(test_separate_connections);
    RUN(test_peer_disconnect);
    RUN(test_connect_failure);
    RUN(test_invalid_arguments);
    RUN(test_limits);

    printf("%d of %d checks failed\n", failure_count, check_count);

    return failure_count == 0 ? 0 : 1;
}
