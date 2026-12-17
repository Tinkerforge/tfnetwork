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

// Self-checking test for the TFModbusTCPClient wire protocol handling. The
// client connects to a fake server that runs in-process on the loopback
// interface and answers with raw frames over plain sockets. Exits with 0 if
// all checks passed, 1 otherwise.
//
// The expectations follow the MODBUS Application Protocol Specification
// V1.1b3 and the MODBUS Messaging on TCP/IP Implementation Guide V1.0b. Where
// the client deliberately deviates from these specifications, for example to
// work around a non-compliant server, the check is marked "SPEC DEVIATION".
//
// Usage: ./test_client_protocol [port]   (default: OS-assigned loopback ports)

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <deque>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>
#include <TFTools/Micros.h>

#include "../src/TFNetwork.h"
#include "../src/TFModbusTCPClient.h"

using FC = TFModbusTCPFunctionCode;
using TR = TFModbusTCPClientTransactionResult;
using CR = TFGenericTCPClientConnectResult;
using DR = TFGenericTCPClientDisconnectReason;
using CS = TFGenericTCPClientConnectionStatus;
using Bytes = std::vector<uint8_t>;

// Limits as defined by the specifications. They are deliberately independent
// of the TF_MODBUS_TCP_* constants, so that wrong constants are detected
constexpr size_t SPEC_MBAP_HEADER_LENGTH         = 7;    // Implementation Guide 3.1.3
constexpr uint16_t SPEC_MAX_PDU_LENGTH           = 253;  // Application Protocol 4.1
constexpr uint16_t SPEC_MAX_MBAP_LENGTH          = 254;  // unit ID + PDU, Implementation Guide 3.1.3
constexpr uint16_t SPEC_MAX_READ_COIL_COUNT      = 2000; // Application Protocol 6.1, 6.2
constexpr uint16_t SPEC_MAX_READ_REGISTER_COUNT  = 125;  // Application Protocol 6.3, 6.4
constexpr uint16_t SPEC_MAX_WRITE_COIL_COUNT     = 1968; // Application Protocol 6.11
constexpr uint16_t SPEC_MAX_WRITE_REGISTER_COUNT = 123;  // Application Protocol 6.12
constexpr uint8_t SPEC_MAX_READ_COIL_BYTE_COUNT      = (SPEC_MAX_READ_COIL_COUNT + 7) / 8;
constexpr uint8_t SPEC_MAX_READ_REGISTER_BYTE_COUNT  = SPEC_MAX_READ_REGISTER_COUNT * 2;
constexpr uint8_t SPEC_MAX_WRITE_COIL_BYTE_COUNT     = (SPEC_MAX_WRITE_COIL_COUNT + 7) / 8;
constexpr uint8_t SPEC_MAX_WRITE_REGISTER_BYTE_COUNT = SPEC_MAX_WRITE_REGISTER_COUNT * 2;

static int check_count = 0;
static int failure_count = 0;

#define CHECK(...) check((__VA_ARGS__), #__VA_ARGS__, __LINE__)
#define EXPECT_REQUEST(...) expect_request(__LINE__, __VA_ARGS__)
#define CHECK_RESULT(...) check_result(__LINE__, __VA_ARGS__)
#define CHECK_IMMEDIATE_RESULT(...) check_immediate_result(__LINE__, __VA_ARGS__)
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

static Bytes frame_raw(uint16_t transaction_id, uint16_t protocol_id, uint16_t frame_length, uint8_t unit_id, const Bytes &pdu)
{
    return cat({u16(transaction_id), u16(protocol_id), u16(frame_length), {unit_id}, pdu});
}

static Bytes frame(uint16_t transaction_id, uint8_t unit_id, const Bytes &pdu)
{
    return frame_raw(transaction_id, 0, static_cast<uint16_t>(1 + pdu.size()), unit_id, pdu);
}

static Bytes raw_bytes(const void *buffer, size_t length)
{
    const uint8_t *bytes = static_cast<const uint8_t *>(buffer);

    return Bytes(bytes, bytes + length);
}

static uint16_t port = 0;
static int listen_fd = -1;

// Binds to the loopback interface. Port 0 lets the OS pick a free port, the
// actual port is stored in bound_port
static int bind_loopback(uint16_t requested_port, uint16_t *bound_port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr;
    socklen_t addr_len = sizeof(addr);
    int reuse_addr = 1;

    memset(&addr, 0, sizeof(addr));

    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(requested_port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (fd < 0
     || setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse_addr, sizeof(reuse_addr)) < 0
     || bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) < 0
     || getsockname(fd, reinterpret_cast<struct sockaddr *>(&addr), &addr_len) < 0) {
        int saved_errno = errno;

        if (fd >= 0) {
            close(fd);
        }

        errno = saved_errno;
        return -1;
    }

    *bound_port = ntohs(addr.sin_port);

    return fd;
}

#define RESOLVE_ERROR 4242

static bool defer_resolve = false;
static std::vector<std::pair<std::string, TFNetworkResolveResultCallback>> deferred_resolves;

// Only resolves dotted IPv4 addresses, everything else fails
static void resolve_now(const char *host, const TFNetworkResolveResultCallback &callback)
{
    struct in_addr in;

    if (inet_pton(AF_INET, host, &in) != 1) {
        callback(nullptr, RESOLVE_ERROR);
        return;
    }

    ip_addr_t address;
    ip_addr_set_ip4_u32_val(address, in.s_addr);

    callback(&address, 0);
}

void TFNetwork::resolve(const char *host, TFNetworkResolveResultCallback &&callback)
{
    if (defer_resolve) {
        deferred_resolves.emplace_back(host, std::move(callback));
    }
    else {
        resolve_now(host, callback);
    }
}

struct Result
{
    size_t count = 0;
    TR result = TR::Success;
    std::string error_message;
};

class Fixture
{
public:
    Fixture(TFModbusTCPByteOrder byte_order = TFModbusTCPByteOrder::Host) : client(byte_order) {}

    ~Fixture()
    {
        client.disconnect();
        close_peer();
    }

    void connect_async(const char *host = "127.0.0.1")
    {
        close_peer();
        connect_results.clear();

        client.connect(host, port,
        [this](CR result, int) {
            connect_results.push_back(result);
        },
        [this](DR reason, int) {
            disconnect_reasons.push_back(reason);
        });
    }

    bool wait_connected(micros_t timeout = 1_s)
    {
        micros_t deadline = calculate_deadline(timeout);

        while (!deadline_elapsed(deadline)) {
            client.tick();

            if (peer_fd < 0) {
                peer_fd = accept(listen_fd, nullptr, nullptr);
            }

            if (!connect_results.empty() && (connect_results.back() != CR::Connected || peer_fd >= 0)) {
                break;
            }

            usleep(100);
        }

        return connect_results.size() == 1 && connect_results[0] == CR::Connected && peer_fd >= 0;
    }

    bool connect()
    {
        connect_async();

        return wait_connected();
    }

    Result &transact(uint8_t unit_id, FC function_code, uint16_t start_address, uint16_t data_count, void *buffer,
                     micros_t timeout = 1_s, uint16_t transaction_id_mask = UINT16_MAX)
    {
        results.emplace_back();
        Result &result = results.back();

        client.transact(unit_id, function_code, start_address, data_count, buffer, timeout,
        [&result](TR transaction_result, const char *error_message) {
            ++result.count;
            result.result        = transaction_result;
            result.error_message = error_message != nullptr ? error_message : "";
        },
        transaction_id_mask);

        return result;
    }

    void pump(micros_t duration)
    {
        micros_t deadline = calculate_deadline(duration);

        while (!deadline_elapsed(deadline)) {
            poll();
            usleep(100);
        }
    }

    // Receives one complete MBAP frame sent by the client
    bool receive_request(Bytes &request, micros_t timeout = 1_s)
    {
        micros_t deadline = calculate_deadline(timeout);

        while (true) {
            if (rx.size() >= 6) {
                size_t total = 6 + ((rx[4] << 8) | rx[5]);

                if (rx.size() >= total) {
                    request.assign(rx.begin(), rx.begin() + total);
                    rx.erase(rx.begin(), rx.begin() + total);
                    return true;
                }
            }

            if (peer_closed || deadline_elapsed(deadline)) {
                return false;
            }

            poll();
            usleep(100);
        }
    }

    // True if the client didn't send anything
    bool no_request(micros_t duration = 50_ms)
    {
        pump(duration);

        return rx.empty();
    }

    void respond(const Bytes &bytes)
    {
        if (send(peer_fd, bytes.data(), bytes.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(bytes.size())) {
            TFNetwork::abortf<128>("send() failed: %s", strerror(errno));
        }
    }

    // Sends one byte at a time and lets the client process each byte separately
    void respond_bytewise(const Bytes &bytes)
    {
        for (uint8_t byte : bytes) {
            respond({byte});
            pump(1_ms);
        }
    }

    bool wait(const Result &result, micros_t timeout = 1_s)
    {
        micros_t deadline = calculate_deadline(timeout);

        while (result.count == 0 && !deadline_elapsed(deadline)) {
            poll();
            usleep(100);
        }

        return result.count > 0;
    }

    bool wait_peer_closed(micros_t timeout = 1_s)
    {
        micros_t deadline = calculate_deadline(timeout);

        while (!peer_closed && !deadline_elapsed(deadline)) {
            poll();
            usleep(100);
        }

        return peer_closed;
    }

    void close_peer()
    {
        if (peer_fd >= 0) {
            close(peer_fd);
            peer_fd = -1;
        }

        rx.clear();
        peer_closed = false;
    }

    size_t count_results(TR result) const
    {
        size_t count = 0;

        for (const Result &r : results) {
            if (r.count > 0 && r.result == result) {
                ++count;
            }
        }

        return count;
    }

    TFModbusTCPClient client;
    std::vector<CR> connect_results;
    std::vector<DR> disconnect_reasons;
    std::deque<Result> results; // deque keeps references stable

private:
    void poll()
    {
        client.tick();

        while (peer_fd >= 0 && !peer_closed) {
            uint8_t buffer[512];
            ssize_t result = recv(peer_fd, buffer, sizeof(buffer), MSG_DONTWAIT);

            if (result > 0) {
                rx.insert(rx.end(), buffer, buffer + result);
            }
            else if (result == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
                peer_closed = true;
            }
            else {
                break;
            }
        }
    }

    int peer_fd = -1;
    Bytes rx;
    bool peer_closed = false;
};

// Checks the request received by the fake server and returns its transaction ID
static uint16_t expect_request(int line, Fixture &f, uint8_t unit_id, const Bytes &pdu)
{
    Bytes actual;

    ++check_count;

    if (!f.receive_request(actual)) {
        ++failure_count;
        printf("FAIL line %d: no request\n  expected: %s\n", line, hex(frame(0, unit_id, pdu)).c_str());
        return 0;
    }

    uint16_t transaction_id = static_cast<uint16_t>((actual[0] << 8) | actual[1]);
    Bytes expected = frame(transaction_id, unit_id, pdu);

    if (actual != expected) {
        ++failure_count;
        printf("FAIL line %d: unexpected request\n  expected: %s\n  actual:   %s\n", line, hex(expected).c_str(), hex(actual).c_str());
    }

    return transaction_id;
}

static void report_result(int line, const Result &r, TR expected)
{
    ++failure_count;
    printf("FAIL line %d: result %s (count=%zu error_message=\"%s\"), expected %s\n", line,
           get_tf_modbus_tcp_client_transaction_result_name(r.result), r.count, r.error_message.c_str(),
           get_tf_modbus_tcp_client_transaction_result_name(expected));
}

static void check_result(int line, Fixture &f, const Result &r, TR expected)
{
    ++check_count;

    if (!f.wait(r)) {
        ++failure_count;
        printf("FAIL line %d: no result, expected %s\n", line, get_tf_modbus_tcp_client_transaction_result_name(expected));
    }
    else if (r.count != 1 || r.result != expected) {
        report_result(line, r, expected);
    }
}

// For results that have to be reported synchronously from within transact()
static void check_immediate_result(int line, const Result &r, TR expected)
{
    ++check_count;

    if (r.count != 1 || r.result != expected) {
        report_result(line, r, expected);
    }
}

static uint16_t round_trip(int line, Fixture &f, uint8_t unit_id, FC function_code, uint16_t start_address, uint16_t data_count, void *buffer,
                           const Bytes &request_pdu, const Bytes &response_pdu, TR expected)
{
    Result &r = f.transact(unit_id, function_code, start_address, data_count, buffer);
    uint16_t transaction_id = expect_request(line, f, unit_id, request_pdu);

    f.respond(frame(transaction_id, unit_id, response_pdu));
    check_result(line, f, r, expected);

    return transaction_id;
}

static void test_connect()
{
    std::vector<CR> results;
    std::vector<int> error_numbers;
    std::vector<DR> reasons;

    auto on_connect = [&](CR result, int error_number) {
        results.push_back(result);
        error_numbers.push_back(error_number);
    };

    auto on_disconnect = [&](DR reason, int) {
        reasons.push_back(reason);
    };

    {
        TFModbusTCPClient client(TFModbusTCPByteOrder::Host);

        client.connect("127.0.0.1", 0, on_connect, on_disconnect);
        client.connect("", port, on_connect, on_disconnect);
        client.connect(nullptr, port, on_connect, on_disconnect);
        client.connect("127.0.0.1", port, on_connect, nullptr);

        CHECK(results == std::vector<CR>{CR::InvalidArgument, CR::InvalidArgument, CR::InvalidArgument, CR::InvalidArgument});
        CHECK(client.get_connection_status() == CS::Disconnected);
    }

    // Abort before the first tick, connecting twice is rejected
    {
        TFModbusTCPClient client(TFModbusTCPByteOrder::Host);

        results.clear();
        client.connect("127.0.0.1", port, on_connect, on_disconnect);
        CHECK(client.get_connection_status() == CS::InProgress);

        client.connect("127.0.0.1", port, on_connect, on_disconnect);
        CHECK(results == std::vector<CR>{CR::AlreadyConnected});

        CHECK(client.disconnect() == TFGenericTCPClientDisconnectResult::Disconnected);
        CHECK(results == std::vector<CR>{CR::AlreadyConnected, CR::AbortRequested});
        CHECK(client.get_connection_status() == CS::Disconnected);
        CHECK(client.disconnect() == TFGenericTCPClientDisconnectResult::NotConnected);
    }

    // Resolve failure reports the error number of the resolver
    {
        TFModbusTCPClient client(TFModbusTCPByteOrder::Host);

        results.clear();
        error_numbers.clear();
        client.connect("unresolvable.invalid", port, on_connect, on_disconnect);
        client.tick();

        CHECK(results == std::vector<CR>{CR::ResolveFailed});
        CHECK(error_numbers == std::vector<int>{RESOLVE_ERROR});
        CHECK(client.get_connection_status() == CS::Disconnected);
    }

    // Connection refused, the port is bound but not listening
    {
        uint16_t refusing_port = 0;
        int refusing_fd = bind_loopback(0, &refusing_port);

        if (refusing_fd < 0) {
            TFNetwork::abortf<128>("could not bind refusing port: %s", strerror(errno));
        }

        TFModbusTCPClient client(TFModbusTCPByteOrder::Host);
        micros_t deadline = calculate_deadline(1_s);

        results.clear();
        error_numbers.clear();
        client.connect("127.0.0.1", refusing_port, on_connect, on_disconnect);

        while (results.empty() && !deadline_elapsed(deadline)) {
            client.tick();
            usleep(100);
        }

        CHECK(results.size() == 1 && (results[0] == CR::SocketConnectFailed || results[0] == CR::SocketConnectAsyncFailed));
        CHECK(error_numbers == std::vector<int>{ECONNREFUSED});
        CHECK(client.get_connection_status() == CS::Disconnected);

        close(refusing_fd);
    }

    CHECK(reasons.empty());

    // Connect, disconnect and reconnect with the same client
    {
        Fixture f;

        if (!CHECK(f.connect())) {
            return;
        }

        CHECK(f.client.get_connection_status() == CS::Connected);

        results.clear();
        f.client.connect("127.0.0.1", port, on_connect, on_disconnect);
        CHECK(results == std::vector<CR>{CR::AlreadyConnected});

        CHECK(f.client.disconnect() == TFGenericTCPClientDisconnectResult::Disconnected);
        CHECK(f.disconnect_reasons == std::vector<DR>{DR::Requested});
        CHECK(f.client.get_connection_status() == CS::Disconnected);
        CHECK(f.wait_peer_closed());
        CHECK(f.client.disconnect() == TFGenericTCPClientDisconnectResult::NotConnected);

        CHECK(f.connect());
        CHECK(f.client.get_connection_status() == CS::Connected);
    }
}

static void test_stale_resolve()
{
    Fixture f;

    defer_resolve = true;
    deferred_resolves.clear();

    f.connect_async();
    f.client.tick();
    CHECK(deferred_resolves.size() == 1);

    f.client.disconnect();
    CHECK(f.connect_results == std::vector<CR>{CR::AbortRequested});

    f.connect_async();
    f.client.tick();
    CHECK(deferred_resolves.size() == 2);

    defer_resolve = false;

    // The resolve result for the aborted connection attempt is ignored
    if (deferred_resolves.size() == 2) {
        resolve_now(deferred_resolves[0].first.c_str(), deferred_resolves[0].second);
        f.pump(50_ms);

        CHECK(f.connect_results.empty());
        CHECK(f.client.get_connection_status() == CS::InProgress);
        CHECK(accept(listen_fd, nullptr, nullptr) < 0);

        resolve_now(deferred_resolves[1].first.c_str(), deferred_resolves[1].second);
        CHECK(f.wait_connected());
    }

    deferred_resolves.clear();
}

static void test_argument_validation()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    uint16_t registers[2] = {0, 0};
    uint8_t coils[2] = {0, 0};
    uint8_t coil_value = 2;
    uint8_t coils_with_unused_bit[2] = {0xFF, 0x04};

    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::ReadHoldingRegisters, 0, 1, nullptr), TR::InvalidArgument);

    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::ReadCoils, 0, 0, coils), TR::InvalidArgument);
    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::ReadCoils, 0, SPEC_MAX_READ_COIL_COUNT + 1, coils), TR::InvalidArgument);
    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::ReadCoils, 65535, 2, coils), TR::InvalidArgument);
    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::ReadDiscreteInputs, 0, 0, coils), TR::InvalidArgument);
    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::ReadDiscreteInputs, 65535, 2, coils), TR::InvalidArgument);

    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::ReadHoldingRegisters, 0, 0, registers), TR::InvalidArgument);
    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::ReadHoldingRegisters, 0, SPEC_MAX_READ_REGISTER_COUNT + 1, registers), TR::InvalidArgument);
    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::ReadHoldingRegisters, 65535, 2, registers), TR::InvalidArgument);
    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::ReadInputRegisters, 0, SPEC_MAX_READ_REGISTER_COUNT + 1, registers), TR::InvalidArgument);
    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::ReadInputRegisters, 65535, 2, registers), TR::InvalidArgument);

    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::WriteSingleCoil, 0, 2, coils), TR::InvalidArgument);
    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::WriteSingleCoil, 0, 1, &coil_value), TR::InvalidArgument);
    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::WriteSingleRegister, 0, 2, registers), TR::InvalidArgument);

    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::WriteMultipleCoils, 0, 0, coils), TR::InvalidArgument);
    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::WriteMultipleCoils, 0, SPEC_MAX_WRITE_COIL_COUNT + 1, coils), TR::InvalidArgument);
    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::WriteMultipleCoils, 65535, 2, coils), TR::InvalidArgument);
    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::WriteMultipleCoils, 0, 10, coils_with_unused_bit), TR::InvalidArgument);

    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::WriteMultipleRegisters, 0, 0, registers), TR::InvalidArgument);
    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::WriteMultipleRegisters, 0, SPEC_MAX_WRITE_REGISTER_COUNT + 1, registers), TR::InvalidArgument);
    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::WriteMultipleRegisters, 65535, 2, registers), TR::InvalidArgument);

    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::MaskWriteRegister, 0, 1, registers), TR::InvalidArgument);
    CHECK_IMMEDIATE_RESULT(f.transact(1, static_cast<FC>(7), 0, 1, registers), TR::InvalidArgument);
    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers, -1_s), TR::InvalidArgument);

    CHECK(f.no_request());
    CHECK(registers[0] == 0 && registers[1] == 0);
}

static void test_not_connected()
{
    uint16_t registers[1] = {0};

    {
        Fixture f;
        CHECK_IMMEDIATE_RESULT(f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers), TR::NotConnected);

        // Still connecting
        f.connect_async();
        CHECK_IMMEDIATE_RESULT(f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers), TR::NotConnected);
    }

    {
        Fixture f;

        if (!CHECK(f.connect())) {
            return;
        }

        f.client.disconnect();
        CHECK_IMMEDIATE_RESULT(f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers), TR::NotConnected);
    }
}

static void test_read_registers()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    uint16_t registers[4] = {0, 0, 0, 0xDEAD};

    ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 100, 3, registers,
               cat({{0x03}, u16(100), u16(3)}),
               cat({{0x03, 0x06}, u16(0x1234), u16(0x5678), u16(0x9ABC)}),
               TR::Success);

    CHECK(registers[0] == 0x1234 && registers[1] == 0x5678 && registers[2] == 0x9ABC);
    CHECK(registers[3] == 0xDEAD);

    ROUND_TRIP(f, 7, FC::ReadInputRegisters, 65535, 1, registers,
               cat({{0x04}, u16(65535), u16(1)}),
               cat({{0x04, 0x02}, u16(0xFFFE)}),
               TR::Success);

    CHECK(registers[0] == 0xFFFE && registers[1] == 0x5678);

    // Maximum register count, every value is checked
    uint16_t many_registers[SPEC_MAX_READ_REGISTER_COUNT];
    std::vector<uint16_t> expected_registers;
    Bytes values;

    for (uint16_t i = 0; i < SPEC_MAX_READ_REGISTER_COUNT; ++i) {
        many_registers[i] = 0xDEAD;
        expected_registers.push_back(static_cast<uint16_t>(0x0100 + i * 3));
        values = cat({values, u16(expected_registers.back())});
    }

    ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, SPEC_MAX_READ_REGISTER_COUNT, many_registers,
               cat({{0x03}, u16(0), u16(SPEC_MAX_READ_REGISTER_COUNT)}),
               cat({{0x03, SPEC_MAX_READ_REGISTER_BYTE_COUNT}, values}),
               TR::Success);

    CHECK(std::vector<uint16_t>(many_registers, many_registers + SPEC_MAX_READ_REGISTER_COUNT) == expected_registers);
}

static void test_read_coils()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    uint8_t coils[3] = {0, 0, 0xAA};

    ROUND_TRIP(f, 1, FC::ReadCoils, 10, 10, coils,
               cat({{0x01}, u16(10), u16(10)}),
               {0x01, 0x02, 0xFF, 0x03},
               TR::Success);

    CHECK(coils[0] == 0xFF && coils[1] == 0x03);
    CHECK(coils[2] == 0xAA);

    ROUND_TRIP(f, 1, FC::ReadDiscreteInputs, 0, 8, coils,
               cat({{0x02}, u16(0), u16(8)}),
               {0x02, 0x01, 0xA5},
               TR::Success);

    CHECK(coils[0] == 0xA5 && coils[1] == 0x03);

    // Maximum coil count, every byte is checked
    uint8_t many_coils[SPEC_MAX_READ_COIL_BYTE_COUNT];
    Bytes coil_values;

    for (size_t i = 0; i < SPEC_MAX_READ_COIL_BYTE_COUNT; ++i) {
        many_coils[i] = 0xEE;
        coil_values.push_back(static_cast<uint8_t>(i * 7));
    }

    ROUND_TRIP(f, 1, FC::ReadCoils, 0, SPEC_MAX_READ_COIL_COUNT, many_coils,
               cat({{0x01}, u16(0), u16(SPEC_MAX_READ_COIL_COUNT)}),
               cat({{0x01, SPEC_MAX_READ_COIL_BYTE_COUNT}, coil_values}),
               TR::Success);

    CHECK(raw_bytes(many_coils, sizeof(many_coils)) == coil_values);
}

static void test_write_single_coil()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    uint8_t on = 1;
    uint8_t off = 0;

    ROUND_TRIP(f, 1, FC::WriteSingleCoil, 20, 1, &on,
               cat({{0x05}, u16(20), u16(0xFF00)}),
               cat({{0x05}, u16(20), u16(0xFF00)}),
               TR::Success);

    ROUND_TRIP(f, 1, FC::WriteSingleCoil, 21, 1, &off,
               cat({{0x05}, u16(21), u16(0x0000)}),
               cat({{0x05}, u16(21), u16(0x0000)}),
               TR::Success);
}

static void test_write_single_register()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    uint16_t value = 0xABCD;

    ROUND_TRIP(f, 1, FC::WriteSingleRegister, 30, 1, &value,
               cat({{0x06}, u16(30), u16(0xABCD)}),
               cat({{0x06}, u16(30), u16(0xABCD)}),
               TR::Success);
}

static void test_write_multiple_coils()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    // Only the bytes covered by the data count are sent
    uint8_t coils[3] = {0xFF, 0x03, 0xEE};

    ROUND_TRIP(f, 1, FC::WriteMultipleCoils, 50, 10, coils,
               cat({{0x0F}, u16(50), u16(10), {0x02, 0xFF, 0x03}}),
               cat({{0x0F}, u16(50), u16(10)}),
               TR::Success);

    // Maximum coil count
    Bytes many_coils(SPEC_MAX_WRITE_COIL_BYTE_COUNT, 0xA5);

    ROUND_TRIP(f, 1, FC::WriteMultipleCoils, 0, SPEC_MAX_WRITE_COIL_COUNT, many_coils.data(),
               cat({{0x0F}, u16(0), u16(SPEC_MAX_WRITE_COIL_COUNT), {SPEC_MAX_WRITE_COIL_BYTE_COUNT}, many_coils}),
               cat({{0x0F}, u16(0), u16(SPEC_MAX_WRITE_COIL_COUNT)}),
               TR::Success);
}

static void test_write_multiple_registers()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    uint16_t registers[3] = {0x1234, 0xABCD, 0xEEEE};

    ROUND_TRIP(f, 1, FC::WriteMultipleRegisters, 40, 2, registers,
               cat({{0x10}, u16(40), u16(2), {0x04}, u16(0x1234), u16(0xABCD)}),
               cat({{0x10}, u16(40), u16(2)}),
               TR::Success);

    // Maximum register count
    uint16_t many_registers[SPEC_MAX_WRITE_REGISTER_COUNT];
    Bytes values;

    for (uint16_t i = 0; i < SPEC_MAX_WRITE_REGISTER_COUNT; ++i) {
        many_registers[i] = static_cast<uint16_t>(i * 5);
        values = cat({values, u16(static_cast<uint16_t>(i * 5))});
    }

    ROUND_TRIP(f, 1, FC::WriteMultipleRegisters, 0, SPEC_MAX_WRITE_REGISTER_COUNT, many_registers,
               cat({{0x10}, u16(0), u16(SPEC_MAX_WRITE_REGISTER_COUNT), {SPEC_MAX_WRITE_REGISTER_BYTE_COUNT}, values}),
               cat({{0x10}, u16(0), u16(SPEC_MAX_WRITE_REGISTER_COUNT)}),
               TR::Success);
}

static void test_mask_write_register()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    // The high and low byte of each mask differ, to detect a missing byte swap
    uint16_t masks[2] = {0xF0E1, 0x0A1B};

    ROUND_TRIP(f, 1, FC::MaskWriteRegister, 60, 2, masks,
               cat({{0x16}, u16(60), u16(0xF0E1), u16(0x0A1B)}),
               cat({{0x16}, u16(60), u16(0xF0E1), u16(0x0A1B)}),
               TR::Success);
}

static void test_network_byte_order()
{
    Fixture f(TFModbusTCPByteOrder::Network);

    if (!CHECK(f.connect())) {
        return;
    }

    // Register values are passed through unmodified in both directions
    uint16_t registers[2] = {0, 0};

    ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 2, registers,
               cat({{0x03}, u16(0), u16(2)}),
               {0x03, 0x04, 0x01, 0x02, 0x01, 0x03},
               TR::Success);

    CHECK(raw_bytes(registers, sizeof(registers)) == Bytes{0x01, 0x02, 0x01, 0x03});

    Bytes write_bytes = {0x12, 0x34, 0xAB, 0xCD};
    memcpy(registers, write_bytes.data(), sizeof(registers));

    ROUND_TRIP(f, 1, FC::WriteMultipleRegisters, 0, 2, registers,
               cat({{0x10}, u16(0), u16(2), {0x04}, write_bytes}),
               cat({{0x10}, u16(0), u16(2)}),
               TR::Success);

    ROUND_TRIP(f, 1, FC::WriteSingleRegister, 0, 1, registers,
               cat({{0x06}, u16(0), {0x12, 0x34}}),
               cat({{0x06}, u16(0), {0x12, 0x34}}),
               TR::Success);

    ROUND_TRIP(f, 1, FC::MaskWriteRegister, 0, 2, registers,
               cat({{0x16}, u16(0), write_bytes}),
               cat({{0x16}, u16(0), write_bytes}),
               TR::Success);
}

static void test_transaction_ids()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    uint16_t registers[1] = {0};
    Bytes request_pdu = cat({{0x03}, u16(0), u16(1)});
    Bytes response_pdu = cat({{0x03, 0x02}, u16(1)});

    // Consecutive transactions use consecutive IDs
    uint16_t transaction_id_1 = ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 1, registers, request_pdu, response_pdu, TR::Success);
    uint16_t transaction_id_2 = ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 1, registers, request_pdu, response_pdu, TR::Success);

    CHECK(transaction_id_2 == static_cast<uint16_t>(transaction_id_1 + 1));

    // Transaction ID mask
    Result &r3 = f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers, 1_s, 0x00FF);
    uint16_t transaction_id_3 = EXPECT_REQUEST(f, 1, request_pdu);

    CHECK(transaction_id_3 == ((transaction_id_2 + 1) & 0x00FF));

    f.respond(frame(transaction_id_3, 1, response_pdu));
    CHECK_RESULT(f, r3, TR::Success);

    // A response with a different transaction ID is ignored
    Result &r4 = f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers);
    uint16_t transaction_id_4 = EXPECT_REQUEST(f, 1, request_pdu);

    registers[0] = 0;
    f.respond(frame(transaction_id_4 ^ 0x8000, 1, cat({{0x03, 0x02}, u16(0xBAD)})));
    f.pump(50_ms);
    CHECK(r4.count == 0);
    CHECK(registers[0] == 0);

    f.respond(frame(transaction_id_4, 1, response_pdu));
    CHECK_RESULT(f, r4, TR::Success);
    CHECK(registers[0] == 1);
}

static void test_serialization()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    uint16_t registers_a[1] = {0};
    uint16_t registers_b[1] = {0};

    Result &a = f.transact(1, FC::ReadHoldingRegisters, 1, 1, registers_a);
    Result &b = f.transact(2, FC::ReadInputRegisters, 2, 1, registers_b);

    // Only one request is on the wire at a time
    uint16_t transaction_id_a = EXPECT_REQUEST(f, 1, cat({{0x03}, u16(1), u16(1)}));
    CHECK(f.no_request());

    f.respond(frame(transaction_id_a, 1, cat({{0x03, 0x02}, u16(0xAAAA)})));
    CHECK_RESULT(f, a, TR::Success);
    CHECK(b.count == 0);

    uint16_t transaction_id_b = EXPECT_REQUEST(f, 2, cat({{0x04}, u16(2), u16(1)}));

    f.respond(frame(transaction_id_b, 2, cat({{0x04, 0x02}, u16(0xBBBB)})));
    CHECK_RESULT(f, b, TR::Success);
    CHECK(registers_a[0] == 0xAAAA && registers_b[0] == 0xBBBB);
}

static void test_transact_from_callback()
{
    uint16_t registers_1[1] = {0};
    uint16_t registers_2[1] = {0};
    Result *second = nullptr;
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    f.client.transact(1, FC::ReadHoldingRegisters, 1, 1, registers_1, 1_s,
    [&](TR result, const char *) {
        CHECK(result == TR::Success);
        second = &f.transact(1, FC::ReadHoldingRegisters, 2, 1, registers_2);
    });

    uint16_t transaction_id_1 = EXPECT_REQUEST(f, 1, cat({{0x03}, u16(1), u16(1)}));
    f.respond(frame(transaction_id_1, 1, cat({{0x03, 0x02}, u16(0x1111)})));

    uint16_t transaction_id_2 = EXPECT_REQUEST(f, 1, cat({{0x03}, u16(2), u16(1)}));

    if (CHECK(second != nullptr)) {
        f.respond(frame(transaction_id_2, 1, cat({{0x03, 0x02}, u16(0x2222)})));
        CHECK_RESULT(f, *second, TR::Success);
    }

    CHECK(registers_1[0] == 0x1111 && registers_2[0] == 0x2222);
}

static void test_queue_limit()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    uint16_t registers[1] = {0};

    for (size_t i = 0; i < TF_MODBUS_TCP_CLIENT_MAX_SCHEDULED_TRANSACTION_COUNT; ++i) {
        CHECK(f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers).count == 0);
    }

    CHECK_IMMEDIATE_RESULT(f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers), TR::NoTransactionAvailable);

    // The pending transaction doesn't count against the limit
    f.client.tick();
    CHECK(f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers).count == 0);

    f.client.disconnect();

    CHECK(f.count_results(TR::Aborted) == TF_MODBUS_TCP_CLIENT_MAX_SCHEDULED_TRANSACTION_COUNT + 1);
    CHECK(f.results.front().error_message == "Connection got closed");
}

static void test_timeout()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    uint16_t registers[1] = {0};

    Result &r1 = f.transact(1, FC::ReadHoldingRegisters, 1, 1, registers, 50_ms);
    uint16_t transaction_id_1 = EXPECT_REQUEST(f, 1, cat({{0x03}, u16(1), u16(1)}));

    CHECK_RESULT(f, r1, TR::Timeout);
    CHECK(r1.error_message.rfind("After ", 0) == 0);

    // A late response to the timed out transaction is ignored
    Result &r2 = f.transact(1, FC::ReadHoldingRegisters, 2, 1, registers);
    uint16_t transaction_id_2 = EXPECT_REQUEST(f, 1, cat({{0x03}, u16(2), u16(1)}));

    f.respond(frame(transaction_id_1, 1, cat({{0x03, 0x02}, u16(0x1111)})));
    f.pump(20_ms);
    f.respond(frame(transaction_id_2, 1, cat({{0x03, 0x02}, u16(0x2222)})));

    CHECK_RESULT(f, r2, TR::Success);
    CHECK(registers[0] == 0x2222);
    CHECK(r1.count == 1);
    CHECK(f.client.get_connection_status() == CS::Connected);
}

static void test_exception_responses()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    uint16_t registers[1] = {0xDEAD};
    Bytes request_pdu = cat({{0x03}, u16(0), u16(1)});
    const uint8_t known_codes[] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x08, 0x0A, 0x0B};
    const uint8_t unknown_codes[] = {0x00, 0x07, 0x09, 0x0C, 0xFF};

    for (uint8_t code : known_codes) {
        ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 1, registers, request_pdu, {0x83, code}, static_cast<TR>(code));
    }

    for (uint8_t code : unknown_codes) {
        ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 1, registers, request_pdu, {0x83, code}, TR::ResponseExceptionCodeUnknown);
    }

    // An exception response PDU is exactly function code and exception code
    ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 1, registers, request_pdu, {0x83}, TR::ResponseFrameLengthMismatch);
    ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 1, registers, request_pdu, {0x83, 0x02, 0x00}, TR::ResponseFrameLengthMismatch);

    CHECK(registers[0] == 0xDEAD);
    CHECK(f.client.get_connection_status() == CS::Connected);
    CHECK(f.disconnect_reasons.empty());

    // The connection is still in sync
    ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 1, registers, request_pdu, cat({{0x03, 0x02}, u16(1)}), TR::Success);
    CHECK(registers[0] == 1);
}

// SPEC DEVIATION: The MBAP length field delimits the frame (Implementation
// Guide 3.1.2, 3.1.3). The Sungrow WiNet-S sends exception responses with a
// frame length of 2 instead of 3 and the exception code follows directly after
// the frame. To handle this the client reads one byte beyond a frame with
// length 2 and an exception function code, but only if exactly one byte is
// available. Known limitation: If the exception code arrives late, then the
// response is rejected and the late byte desynchronizes the framing
static void test_short_exception_response()
{
    uint16_t registers[1] = {0xDEAD};
    Bytes request_pdu = cat({{0x03}, u16(0), u16(1)});

    // Matching transaction
    {
        Fixture f;

        if (!CHECK(f.connect())) {
            return;
        }

        Result &r = f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers);
        uint16_t transaction_id = EXPECT_REQUEST(f, 1, request_pdu);

        f.respond(frame_raw(transaction_id, 0, 2, 1, {0x83, 0x02}));
        CHECK_RESULT(f, r, TR::ModbusIllegalDataAddress);

        ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 1, registers, request_pdu, cat({{0x03, 0x02}, u16(1)}), TR::Success);
        CHECK(registers[0] == 1);
        CHECK(f.disconnect_reasons.empty());
    }

    // If more than one byte follows the frame, even if only a fragment of the
    // next header, then these bytes belong to the next frame and the short
    // exception response is rejected
    {
        Fixture f;

        if (!CHECK(f.connect())) {
            return;
        }

        Result &r1 = f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers);
        uint16_t transaction_id_1 = EXPECT_REQUEST(f, 1, request_pdu);
        Result &r2 = f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers);
        uint16_t transaction_id_2 = static_cast<uint16_t>(transaction_id_1 + 1);
        Bytes response_2 = frame(transaction_id_2, 1, cat({{0x03, 0x02}, u16(5)}));

        f.respond(cat({frame_raw(transaction_id_1, 0, 2, 1, {0x83}), Bytes(response_2.begin(), response_2.begin() + 2)}));
        CHECK_RESULT(f, r1, TR::ResponseFrameLengthMismatch);

        CHECK(EXPECT_REQUEST(f, 1, request_pdu) == transaction_id_2);

        f.respond(Bytes(response_2.begin() + 2, response_2.end()));
        CHECK_RESULT(f, r2, TR::Success);
        CHECK(registers[0] == 5);
        CHECK(f.disconnect_reasons.empty());
    }

    // Unknown transaction ID while another transaction is pending, the
    // exception code has to be consumed anyway
    {
        Fixture f;

        if (!CHECK(f.connect())) {
            return;
        }

        Result &r = f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers);
        uint16_t transaction_id = EXPECT_REQUEST(f, 1, request_pdu);

        f.respond(frame_raw(transaction_id ^ 0x8000, 0, 2, 1, {0x83, 0x02}));
        f.pump(50_ms);
        CHECK(r.count == 0);

        f.respond(frame(transaction_id, 1, cat({{0x03, 0x02}, u16(4)})));
        CHECK_RESULT(f, r, TR::Success);
        CHECK(registers[0] == 4);
        CHECK(f.disconnect_reasons.empty());
    }

    // Unknown transaction ID while no transaction is pending, the exception
    // code has to be consumed anyway
    {
        Fixture f;

        if (!CHECK(f.connect())) {
            return;
        }

        f.respond(frame_raw(0x4242, 0, 2, 1, {0x83, 0x02}));
        f.pump(50_ms);

        ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 1, registers, request_pdu, cat({{0x03, 0x02}, u16(2)}), TR::Success);
        CHECK(registers[0] == 2);
        CHECK(f.disconnect_reasons.empty());
    }

    // Unit ID mismatch, the exception code has to be consumed anyway
    {
        Fixture f;

        if (!CHECK(f.connect())) {
            return;
        }

        Result &r = f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers);
        uint16_t transaction_id = EXPECT_REQUEST(f, 1, request_pdu);

        f.respond(frame_raw(transaction_id, 0, 2, 2, {0x83, 0x02}));
        CHECK_RESULT(f, r, TR::ResponseUnitIDMismatch);

        ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 1, registers, request_pdu, cat({{0x03, 0x02}, u16(3)}), TR::Success);
        CHECK(registers[0] == 3);
        CHECK(f.disconnect_reasons.empty());
    }
}

static void test_response_mismatches()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    uint16_t registers[2] = {0xDEAD, 0xDEAD};
    Bytes read_pdu = cat({{0x03}, u16(0), u16(2)});

    {
        Result &r = f.transact(1, FC::ReadHoldingRegisters, 0, 2, registers);
        uint16_t transaction_id = EXPECT_REQUEST(f, 1, read_pdu);

        f.respond(frame(transaction_id, 2, cat({{0x03, 0x04}, u16(1), u16(2)})));
        CHECK_RESULT(f, r, TR::ResponseUnitIDMismatch);
    }

    ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 2, registers, read_pdu, cat({{0x04, 0x04}, u16(1), u16(2)}), TR::ResponseFunctionCodeMismatch);
    ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 2, registers, read_pdu, {0x84, 0x02}, TR::ResponseFunctionCodeMismatch);
    ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 2, registers, read_pdu, cat({{0x03, 0x02}, u16(1), u16(2)}), TR::ResponseByteCountMismatch);
    ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 2, registers, read_pdu, cat({{0x03, 0x04}, u16(1)}), TR::ResponseFrameLengthMismatch);

    // The response PDU length is defined by the request, excess bytes are not accepted
    ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 2, registers, read_pdu, cat({{0x03, 0x04}, u16(1), u16(2), {0x00, 0x00}}), TR::ResponseFrameLengthMismatch);
    ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 2, registers, read_pdu, cat({{0x03, 0x06}, u16(1), u16(2), u16(3)}), TR::ResponseFrameLengthMismatch);

    CHECK(registers[0] == 0xDEAD && registers[1] == 0xDEAD);

    uint8_t coils[2] = {0xEE, 0xEE};

    ROUND_TRIP(f, 1, FC::ReadCoils, 0, 9, coils, cat({{0x01}, u16(0), u16(9)}), {0x01, 0x01, 0xFF, 0xFF}, TR::ResponseByteCountMismatch);
    ROUND_TRIP(f, 1, FC::ReadCoils, 0, 9, coils, cat({{0x01}, u16(0), u16(9)}), {0x01, 0x02, 0xFF}, TR::ResponseFrameLengthMismatch);
    ROUND_TRIP(f, 1, FC::ReadCoils, 0, 9, coils, cat({{0x01}, u16(0), u16(9)}), {0x01, 0x02, 0xFF, 0x01, 0x00}, TR::ResponseFrameLengthMismatch);

    CHECK(coils[0] == 0xEE && coils[1] == 0xEE);

    uint8_t on = 1;
    Bytes coil_pdu = cat({{0x05}, u16(20), u16(0xFF00)});

    ROUND_TRIP(f, 1, FC::WriteSingleCoil, 20, 1, &on, coil_pdu, cat({{0x05}, u16(21), u16(0xFF00)}), TR::ResponseStartAddressMismatch);
    ROUND_TRIP(f, 1, FC::WriteSingleCoil, 20, 1, &on, coil_pdu, cat({{0x05}, u16(20), u16(0x0000)}), TR::ResponseDataValueMismatch);
    ROUND_TRIP(f, 1, FC::WriteSingleCoil, 20, 1, &on, coil_pdu, cat({{0x05}, u16(20)}), TR::ResponseFrameLengthMismatch);
    ROUND_TRIP(f, 1, FC::WriteSingleCoil, 20, 1, &on, coil_pdu, cat({coil_pdu, {0x00}}), TR::ResponseFrameLengthMismatch);

    uint16_t value = 0xABCD;
    Bytes register_pdu = cat({{0x06}, u16(30), u16(0xABCD)});

    ROUND_TRIP(f, 1, FC::WriteSingleRegister, 30, 1, &value, register_pdu, cat({{0x06}, u16(31), u16(0xABCD)}), TR::ResponseStartAddressMismatch);
    ROUND_TRIP(f, 1, FC::WriteSingleRegister, 30, 1, &value, register_pdu, cat({{0x06}, u16(30), u16(0xABCE)}), TR::ResponseDataValueMismatch);
    ROUND_TRIP(f, 1, FC::WriteSingleRegister, 30, 1, &value, register_pdu, cat({register_pdu, {0x00}}), TR::ResponseFrameLengthMismatch);

    uint16_t write_registers[2] = {1, 2};
    Bytes write_pdu = cat({{0x10}, u16(40), u16(2), {0x04}, u16(1), u16(2)});

    ROUND_TRIP(f, 1, FC::WriteMultipleRegisters, 40, 2, write_registers, write_pdu, cat({{0x10}, u16(41), u16(2)}), TR::ResponseStartAddressMismatch);
    ROUND_TRIP(f, 1, FC::WriteMultipleRegisters, 40, 2, write_registers, write_pdu, cat({{0x10}, u16(40), u16(3)}), TR::ResponseDataCountMismatch);
    ROUND_TRIP(f, 1, FC::WriteMultipleRegisters, 40, 2, write_registers, write_pdu, cat({{0x10}, u16(40)}), TR::ResponseFrameLengthMismatch);
    ROUND_TRIP(f, 1, FC::WriteMultipleRegisters, 40, 2, write_registers, write_pdu, write_pdu, TR::ResponseFrameLengthMismatch);

    uint8_t write_coils[1] = {0x01};
    Bytes write_coils_pdu = cat({{0x0F}, u16(50), u16(1), {0x01, 0x01}});

    ROUND_TRIP(f, 1, FC::WriteMultipleCoils, 50, 1, write_coils, write_coils_pdu, cat({{0x0F}, u16(50), u16(2)}), TR::ResponseDataCountMismatch);
    ROUND_TRIP(f, 1, FC::WriteMultipleCoils, 50, 1, write_coils, write_coils_pdu, write_coils_pdu, TR::ResponseFrameLengthMismatch);

    uint16_t masks[2] = {0xF0E1, 0x0A1B};
    Bytes mask_pdu = cat({{0x16}, u16(60), u16(0xF0E1), u16(0x0A1B)});

    ROUND_TRIP(f, 1, FC::MaskWriteRegister, 60, 2, masks, mask_pdu, cat({{0x16}, u16(61), u16(0xF0E1), u16(0x0A1B)}), TR::ResponseStartAddressMismatch);
    ROUND_TRIP(f, 1, FC::MaskWriteRegister, 60, 2, masks, mask_pdu, cat({{0x16}, u16(60), u16(0xE1F0), u16(0x0A1B)}), TR::ResponseAndMaskMismatch);
    ROUND_TRIP(f, 1, FC::MaskWriteRegister, 60, 2, masks, mask_pdu, cat({{0x16}, u16(60), u16(0xF0E1), u16(0x1B0A)}), TR::ResponseOrMaskMismatch);
    ROUND_TRIP(f, 1, FC::MaskWriteRegister, 60, 2, masks, mask_pdu, cat({{0x16}, u16(60), u16(0xF0E1)}), TR::ResponseFrameLengthMismatch);
    ROUND_TRIP(f, 1, FC::MaskWriteRegister, 60, 2, masks, mask_pdu, cat({mask_pdu, {0x00}}), TR::ResponseFrameLengthMismatch);

    // None of this is a reason to disconnect
    CHECK(f.client.get_connection_status() == CS::Connected);
    CHECK(f.disconnect_reasons.empty());

    // The connection is still in sync
    ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 2, registers, read_pdu, cat({{0x03, 0x04}, u16(1), u16(2)}), TR::Success);
    CHECK(registers[0] == 1 && registers[1] == 2);
}

// Unused bits of the last byte have to be zero (Application Protocol 6.1, 6.2)
static void test_read_coil_padding()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    for (uint16_t used_bits = 1; used_bits < 8; ++used_bits) {
        uint16_t data_count = static_cast<uint16_t>(8 + used_bits);
        uint8_t last_byte = static_cast<uint8_t>((1u << used_bits) - 1);
        uint8_t first_padding_bit = static_cast<uint8_t>(1u << used_bits);
        Bytes request_pdu = cat({{0x01}, u16(0), u16(data_count)});
        uint8_t coils[3] = {0xEE, 0xEE, 0xEE};
        int previous_failure_count = failure_count;

        // Rejected responses leave the buffer untouched
        ROUND_TRIP(f, 1, FC::ReadCoils, 0, data_count, coils, request_pdu,
                   {0x01, 0x02, 0xFF, static_cast<uint8_t>(last_byte | first_padding_bit)},
                   TR::ResponsePaddingBitsNotZero);

        ROUND_TRIP(f, 1, FC::ReadCoils, 0, data_count, coils, request_pdu,
                   {0x01, 0x02, 0xFF, static_cast<uint8_t>(last_byte | 0x80)},
                   TR::ResponsePaddingBitsNotZero);

        CHECK(coils[0] == 0xEE && coils[1] == 0xEE && coils[2] == 0xEE);

        ROUND_TRIP(f, 1, FC::ReadCoils, 0, data_count, coils, request_pdu, {0x01, 0x02, 0xFF, last_byte}, TR::Success);

        CHECK(coils[0] == 0xFF && coils[1] == last_byte && coils[2] == 0xEE);

        if (failure_count != previous_failure_count) {
            printf("  with used_bits=%u\n", used_bits);
        }
    }

    uint8_t inputs[1] = {0xEE};
    Bytes request_pdu = cat({{0x02}, u16(0), u16(1)});

    ROUND_TRIP(f, 1, FC::ReadDiscreteInputs, 0, 1, inputs, request_pdu, {0x02, 0x01, 0x03}, TR::ResponsePaddingBitsNotZero);
    CHECK(inputs[0] == 0xEE);

    ROUND_TRIP(f, 1, FC::ReadDiscreteInputs, 0, 1, inputs, request_pdu, {0x02, 0x01, 0x01}, TR::Success);
    CHECK(inputs[0] == 0x01);

    CHECK(f.disconnect_reasons.empty());
}

static void test_partial_responses()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    uint16_t registers[2] = {0, 0};
    Bytes request_pdu = cat({{0x03}, u16(0), u16(2)});

    {
        Result &r = f.transact(1, FC::ReadHoldingRegisters, 0, 2, registers);
        uint16_t transaction_id = EXPECT_REQUEST(f, 1, request_pdu);
        Bytes response = frame(transaction_id, 1, cat({{0x03, 0x04}, u16(0x1111), u16(0x2222)}));

        // Split within the header
        f.respond(Bytes(response.begin(), response.begin() + 3));
        f.pump(20_ms);
        CHECK(r.count == 0);

        // Split within the payload
        f.respond(Bytes(response.begin() + 3, response.begin() + 9));
        f.pump(20_ms);
        CHECK(r.count == 0);

        f.respond(Bytes(response.begin() + 9, response.end()));
        CHECK_RESULT(f, r, TR::Success);
        CHECK(registers[0] == 0x1111 && registers[1] == 0x2222);
    }

    // Every byte separately
    {
        Result &r = f.transact(1, FC::ReadHoldingRegisters, 0, 2, registers);
        uint16_t transaction_id = EXPECT_REQUEST(f, 1, request_pdu);

        f.respond_bytewise(frame(transaction_id, 1, cat({{0x03, 0x04}, u16(0x3333), u16(0x4444)})));
        CHECK_RESULT(f, r, TR::Success);
        CHECK(registers[0] == 0x3333 && registers[1] == 0x4444);
    }
}

static void test_trailing_bytes()
{
    uint16_t registers[1] = {0};
    Bytes request_pdu = cat({{0x03}, u16(0), u16(1)});

    // Frames are delimited by the length field only. Bytes following a frame
    // belong to the next frame, even if they arrive together with this frame
    {
        Fixture f;

        if (!CHECK(f.connect())) {
            return;
        }

        Result &r1 = f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers);
        uint16_t transaction_id_1 = EXPECT_REQUEST(f, 1, request_pdu);
        Result &r2 = f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers);
        uint16_t transaction_id_2 = static_cast<uint16_t>(transaction_id_1 + 1);
        Bytes response_2 = frame(transaction_id_2, 1, cat({{0x03, 0x02}, u16(8)}));

        f.respond(cat({frame(transaction_id_1, 1, cat({{0x03, 0x02}, u16(7)})), Bytes(response_2.begin(), response_2.begin() + 2)}));
        CHECK_RESULT(f, r1, TR::Success);
        CHECK(registers[0] == 7);

        CHECK(EXPECT_REQUEST(f, 1, request_pdu) == transaction_id_2);

        f.respond(Bytes(response_2.begin() + 2, response_2.end()));
        CHECK_RESULT(f, r2, TR::Success);
        CHECK(registers[0] == 8);
        CHECK(f.disconnect_reasons.empty());
    }

    // Garbage following a frame is parsed as the next header
    {
        Fixture f;

        if (!CHECK(f.connect())) {
            return;
        }

        Result &r = f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers);
        uint16_t transaction_id = EXPECT_REQUEST(f, 1, request_pdu);

        f.respond(cat({frame(transaction_id, 1, cat({{0x03, 0x02}, u16(9)})), Bytes(SPEC_MBAP_HEADER_LENGTH, 0x00)}));
        CHECK_RESULT(f, r, TR::Success);
        CHECK(registers[0] == 9);

        CHECK(f.wait_peer_closed());
        CHECK(f.disconnect_reasons == std::vector<DR>{DR::ProtocolError});
        CHECK(f.client.get_connection_status() == CS::Disconnected);
    }
}

static void test_unsolicited_response()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    uint16_t registers[1] = {0};

    f.respond(frame(0x4242, 1, cat({{0x03, 0x02}, u16(0xBAD)})));
    f.pump(50_ms);

    CHECK(f.client.get_connection_status() == CS::Connected);
    CHECK(f.disconnect_reasons.empty());

    ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 1, registers,
               cat({{0x03}, u16(0), u16(1)}),
               cat({{0x03, 0x02}, u16(9)}),
               TR::Success);

    CHECK(registers[0] == 9);
}

static void test_protocol_errors()
{
    uint16_t registers[1] = {0};
    Bytes request_pdu = cat({{0x03}, u16(0), u16(1)});

    // SPEC DEVIATION: A response with a protocol ID other than 0 is not a
    // MODBUS response and has to be discarded (Implementation Guide 4.4.1.3).
    // Mixed protocol devices have never been observed, therefore the client
    // treats it as a protocol error and closes the connection instead.
    //
    // An invalid frame length breaks the framing. The protocol ID is checked
    // before the frame length
    struct Case
    {
        uint16_t protocol_id;
        uint16_t frame_length;
        TR expected;
    };

    const Case cases[] = {
        {1,      6,                        TR::Aborted},
        {0xFFFF, 6,                        TR::Aborted},
        {1,      0,                        TR::Aborted},
        {0,      0,                        TR::ResponseFrameShorterThanMinimum},
        {0,      1,                        TR::ResponseFrameShorterThanMinimum},
        {0,      SPEC_MAX_MBAP_LENGTH + 1, TR::ResponseFrameLongerThanMaximum},
        {0,      UINT16_MAX,               TR::ResponseFrameLongerThanMaximum},
    };

    for (const Case &c : cases) {
        Fixture f;

        if (!CHECK(f.connect())) {
            return;
        }

        Result &pending = f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers);
        uint16_t transaction_id = EXPECT_REQUEST(f, 1, request_pdu);
        Result &scheduled = f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers);

        f.respond(frame_raw(transaction_id, c.protocol_id, c.frame_length, 1, {}));

        CHECK_RESULT(f, pending, c.expected);
        CHECK_RESULT(f, scheduled, TR::Aborted);
        CHECK(f.disconnect_reasons == std::vector<DR>{DR::ProtocolError});
        CHECK(f.client.get_connection_status() == CS::Disconnected);
        CHECK(f.wait_peer_closed());
    }

    // The longest valid frame is received completely. No supported response
    // is that long, but the framing has to stay intact
    {
        Fixture f;

        if (!CHECK(f.connect())) {
            return;
        }

        ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 1, registers, request_pdu,
                   cat({{0x03, 0x02}, u16(5), Bytes(SPEC_MAX_PDU_LENGTH - 4, 0x00)}),
                   TR::ResponseFrameLengthMismatch);

        CHECK(registers[0] == 0);
        CHECK(f.client.get_connection_status() == CS::Connected);
        CHECK(f.disconnect_reasons.empty());

        ROUND_TRIP(f, 1, FC::ReadHoldingRegisters, 0, 1, registers, request_pdu, cat({{0x03, 0x02}, u16(5)}), TR::Success);
        CHECK(registers[0] == 5);
    }
}

static void test_peer_disconnect()
{
    uint16_t registers[1] = {0};
    Bytes request_pdu = cat({{0x03}, u16(0), u16(1)});

    // Between frames
    {
        Fixture f;

        if (!CHECK(f.connect())) {
            return;
        }

        Result &pending = f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers);
        EXPECT_REQUEST(f, 1, request_pdu);
        Result &scheduled = f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers);

        f.close_peer();

        CHECK_RESULT(f, pending, TR::Aborted);
        CHECK_RESULT(f, scheduled, TR::Aborted);
        CHECK(f.disconnect_reasons == std::vector<DR>{DR::DisconnectedByPeer});
        CHECK(f.client.get_connection_status() == CS::Disconnected);
    }

    // Within a frame, after the header
    {
        Fixture f;

        if (!CHECK(f.connect())) {
            return;
        }

        Result &pending = f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers);
        uint16_t transaction_id = EXPECT_REQUEST(f, 1, request_pdu);
        Result &scheduled = f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers);

        f.respond(frame_raw(transaction_id, 0, 5, 1, {}));
        f.pump(20_ms);
        f.close_peer();

        CHECK_RESULT(f, pending, TR::DisconnectedByPeer);
        CHECK_RESULT(f, scheduled, TR::Aborted);
        CHECK(f.disconnect_reasons == std::vector<DR>{DR::DisconnectedByPeer});
        CHECK(f.client.get_connection_status() == CS::Disconnected);
    }
}

static void test_client_disconnect()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    uint16_t registers[1] = {0};

    Result &pending = f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers);
    EXPECT_REQUEST(f, 1, cat({{0x03}, u16(0), u16(1)}));
    Result &scheduled = f.transact(1, FC::ReadHoldingRegisters, 0, 1, registers);

    CHECK(f.client.disconnect() == TFGenericTCPClientDisconnectResult::Disconnected);

    CHECK_IMMEDIATE_RESULT(pending, TR::Aborted);
    CHECK_IMMEDIATE_RESULT(scheduled, TR::Aborted);
    CHECK(f.disconnect_reasons == std::vector<DR>{DR::Requested});
    CHECK(f.wait_peer_closed());
}

static void run(const char *name, void (*test)())
{
    int previous_failure_count = failure_count;

    printf("TEST %s\n", name);

    test();

    printf("%s %s\n", failure_count == previous_failure_count ? "PASS" : "FAIL", name);
}

#define RUN(test) run(#test, test)

int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);

    if (argc > 1) {
        unsigned long port_arg = strtoul(argv[1], nullptr, 10);

        if (port_arg == 0 || port_arg >= UINT16_MAX) {
            printf("invalid port: %s\n", argv[1]);
            return 1;
        }

        port = static_cast<uint16_t>(port_arg);
    }

    listen_fd = bind_loopback(port, &port);

    if (listen_fd < 0
     || listen(listen_fd, 5) < 0
     || fcntl(listen_fd, F_SETFL, fcntl(listen_fd, F_GETFL, 0) | O_NONBLOCK) < 0) {
        printf("could not listen on port %u: %s\n", port, strerror(errno));
        return 1;
    }

    RUN(test_connect);
    RUN(test_stale_resolve);
    RUN(test_argument_validation);
    RUN(test_not_connected);
    RUN(test_read_registers);
    RUN(test_read_coils);
    RUN(test_write_single_coil);
    RUN(test_write_single_register);
    RUN(test_write_multiple_coils);
    RUN(test_write_multiple_registers);
    RUN(test_mask_write_register);
    RUN(test_network_byte_order);
    RUN(test_transaction_ids);
    RUN(test_serialization);
    RUN(test_transact_from_callback);
    RUN(test_queue_limit);
    RUN(test_timeout);
    RUN(test_exception_responses);
    RUN(test_short_exception_response);
    RUN(test_response_mismatches);
    RUN(test_read_coil_padding);
    RUN(test_partial_responses);
    RUN(test_trailing_bytes);
    RUN(test_unsolicited_response);
    RUN(test_protocol_errors);
    RUN(test_peer_disconnect);
    RUN(test_client_disconnect);

    close(listen_fd);

    printf("%d of %d checks failed\n", failure_count, check_count);

    return failure_count == 0 ? 0 : 1;
}
