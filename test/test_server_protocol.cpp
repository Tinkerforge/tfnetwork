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

// Self-checking test for the TFModbusTCPServer wire protocol handling. The
// server runs in-process on the loopback interface and is fed raw frames over
// plain sockets. Exits with 0 if all checks passed, 1 otherwise.
//
// The expectations follow the MODBUS Application Protocol Specification
// V1.1b3 and the MODBUS Messaging on TCP/IP Implementation Guide V1.0b. Where
// the server deliberately deviates from these specifications, the check is
// marked "SPEC DEVIATION".
//
// Usage: ./test_server_protocol [port]   (default: OS-assigned loopback ports)

#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <netinet/tcp.h>
#include <algorithm>
#include <initializer_list>
#include <string>
#include <vector>
#include <TFTools/Micros.h>

#include "../src/TFNetwork.h"
#include "../src/TFModbusTCPServer.h"

using FC = TFModbusTCPFunctionCode;
using EC = TFModbusTCPExceptionCode;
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

#define CHECK(condition) check((condition), #condition, __LINE__)
#define CHECK_RESPONSE(connection, expected) check_response((connection), (expected), __LINE__)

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

static std::vector<uint16_t> host_registers(const Bytes &data)
{
    std::vector<uint16_t> registers(data.size() / 2);

    memcpy(registers.data(), data.data(), registers.size() * 2);

    return registers;
}

static Bytes host_bytes(std::initializer_list<uint16_t> registers)
{
    Bytes result(registers.size() * 2);

    memcpy(result.data(), registers.begin(), result.size());

    return result;
}

static Bytes raw_bytes(const void *buffer, size_t length)
{
    const uint8_t *bytes = static_cast<const uint8_t *>(buffer);

    return Bytes(bytes, bytes + length);
}

struct Request
{
    uint8_t unit_id;
    FC function_code;
    uint16_t start_address;
    uint16_t data_count;
    Bytes data; // copy of the values passed to a write request
    void *data_values; // only valid until the next request on the same connection
};

// Returns a loopback port that is currently free, or 0 on error
static uint16_t find_free_port()
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr;
    socklen_t addr_len = sizeof(addr);
    uint16_t free_port = 0;

    memset(&addr, 0, sizeof(addr));

    addr.sin_family      = AF_INET;
    addr.sin_port        = 0;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (fd >= 0
     && bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) == 0
     && getsockname(fd, reinterpret_cast<struct sockaddr *>(&addr), &addr_len) == 0) {
        free_port = ntohs(addr.sin_port);
    }

    if (fd >= 0) {
        close(fd);
    }

    return free_port;
}

class TestServer
{
public:
    TestServer(TFModbusTCPByteOrder byte_order) : server(byte_order) {}
    ~TestServer() { server.stop(); }

    // Port 0 picks a free port. The server cannot bind port 0 itself, so the
    // free port is looked up first and the lookup is retried if another
    // process took the port in between
    bool start(uint16_t requested_port = 0)
    {
        if (requested_port != 0) {
            return start_on(requested_port);
        }

        for (int attempt = 0; attempt < 10; ++attempt) {
            uint16_t free_port = find_free_port();

            if (free_port != 0 && start_on(free_port)) {
                return true;
            }

            if (free_port != 0 && errno != EADDRINUSE) {
                return false;
            }
        }

        return false;
    }

    uint16_t get_port() const
    {
        return port;
    }

    void tick()
    {
        server.tick();
    }

    void pump(micros_t duration)
    {
        micros_t deadline = calculate_deadline(duration);

        while (!deadline_elapsed(deadline)) {
            server.tick();
            usleep(100);
        }
    }

    size_t count_disconnect_reasons(TFModbusTCPServerDisconnectReason reason) const
    {
        return std::count(disconnect_reasons.begin(), disconnect_reasons.end(), reason);
    }

    std::vector<Request> requests;
    std::vector<TFModbusTCPServerDisconnectReason> disconnect_reasons;
    EC exception_code = EC::Success;

private:
    bool start_on(uint16_t start_port)
    {
        ip_addr_t bind_address;
        ip_addr_set_ip4_u32_val(bind_address, htonl(INADDR_LOOPBACK));

        if (!server.start(&bind_address, start_port,
        [](uint64_t, const ip_addr_t *, uint16_t) {},
        [this](uint64_t, const ip_addr_t *, uint16_t, TFModbusTCPServerDisconnectReason reason, int) {
            disconnect_reasons.push_back(reason);
        },
        [this](uint64_t, uint8_t unit_id, FC function_code, uint16_t start_address, uint16_t data_count, void *data_values) {
            Request request{unit_id, function_code, start_address, data_count, {}, data_values};
            uint8_t *bytes = static_cast<uint8_t *>(data_values);

            switch (function_code) {
            case FC::ReadCoils:
            case FC::ReadDiscreteInputs:
                // Set all bits, including the unused bits of the last byte, to check that the server masks them
                memset(bytes, 0xFF, (data_count + 7) / 8);
                break;

            case FC::ReadHoldingRegisters:
            case FC::ReadInputRegisters:
                for (uint16_t i = 0; i < data_count; ++i) {
                    uint16_t value = static_cast<uint16_t>(start_address + i);
                    memcpy(bytes + i * 2, &value, 2); // data_values is not necessarily 2-byte aligned
                }

                break;

            case FC::WriteMultipleCoils:
                request.data.assign(bytes, bytes + (data_count + 7) / 8);
                break;

            default: // WriteMultipleRegisters, MaskWriteRegister
                request.data.assign(bytes, bytes + data_count * 2);
                break;
            }

            requests.push_back(request);

            return exception_code;
        })) {
            return false;
        }

        port = start_port;

        return true;
    }

    TFModbusTCPServer server;
    uint16_t port = 0;
};

class TestConnection
{
public:
    TestConnection(TestServer &server_, uint16_t port) : server(server_)
    {
        fd = socket(AF_INET, SOCK_STREAM, 0);

        if (fd < 0) {
            TFNetwork::abortf<128>("socket() failed: %s", strerror(errno));
        }

        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));

        addr.sin_family      = AF_INET;
        addr.sin_port        = htons(port);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

        if (connect(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) < 0) {
            TFNetwork::abortf<128>("connect() failed: %s", strerror(errno));
        }

        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    }

    ~TestConnection()
    {
        close();
    }

    void close()
    {
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
    }

    void send(const Bytes &bytes)
    {
        if (::send(fd, bytes.data(), bytes.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(bytes.size())) {
            TFNetwork::abortf<128>("send() failed: %s", strerror(errno));
        }
    }

    // Sends one byte at a time and lets the server process each byte separately
    void send_bytewise(const Bytes &bytes)
    {
        for (uint8_t byte : bytes) {
            send({byte});
            server.pump(1_ms);
        }
    }

    // Receives one complete MBAP frame
    bool receive(Bytes &response, micros_t timeout = 1_s)
    {
        micros_t deadline = calculate_deadline(timeout);

        while (true) {
            if (rx.size() >= 6) {
                size_t total = 6 + ((rx[4] << 8) | rx[5]);

                if (rx.size() >= total) {
                    response.assign(rx.begin(), rx.begin() + total);
                    rx.erase(rx.begin(), rx.begin() + total);
                    return true;
                }
            }

            if (closed || deadline_elapsed(deadline)) {
                return false;
            }

            poll();
            usleep(100);
        }
    }

    // True if the server closed the connection without sending anything
    bool closed_without_response(micros_t timeout = 1_s)
    {
        micros_t deadline = calculate_deadline(timeout);

        while (!closed && !deadline_elapsed(deadline)) {
            poll();
            usleep(100);
        }

        return closed && rx.empty();
    }

    // True if the server neither sent anything nor closed the connection
    bool silent(micros_t duration = 100_ms)
    {
        micros_t deadline = calculate_deadline(duration);

        while (!deadline_elapsed(deadline)) {
            poll();
            usleep(100);
        }

        return !closed && rx.empty();
    }

private:
    void poll()
    {
        server.tick();

        while (!closed) {
            uint8_t buffer[512];
            ssize_t result = recv(fd, buffer, sizeof(buffer), MSG_DONTWAIT);

            if (result > 0) {
                rx.insert(rx.end(), buffer, buffer + result);
            }
            else if (result == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
                closed = true;
            }
            else {
                break;
            }
        }
    }

    TestServer &server;
    int fd;
    Bytes rx;
    bool closed = false;
};

static void check_response(TestConnection &connection, const Bytes &expected, int line)
{
    Bytes actual;

    ++check_count;

    if (!connection.receive(actual)) {
        ++failure_count;
        printf("FAIL line %d: no response\n  expected: %s\n", line, hex(expected).c_str());
    }
    else if (actual != expected) {
        ++failure_count;
        printf("FAIL line %d: unexpected response\n  expected: %s\n  actual:   %s\n", line, hex(expected).c_str(), hex(actual).c_str());
    }
}

static void test_read_registers(TestServer &server, uint16_t port)
{
    TestConnection c(server, port);

    c.send(frame(0x1234, 1, cat({{0x03}, u16(100), u16(3)})));
    CHECK_RESPONSE(c, frame(0x1234, 1, cat({{0x03, 0x06}, u16(100), u16(101), u16(102)})));

    if (CHECK(server.requests.size() == 1)) {
        const Request &r = server.requests[0];

        CHECK(r.unit_id == 1);
        CHECK(r.function_code == FC::ReadHoldingRegisters);
        CHECK(r.start_address == 100);
        CHECK(r.data_count == 3);
    }

    // Transaction ID and unit ID are echoed
    c.send(frame(0xBEEF, 7, cat({{0x04}, u16(0), u16(1)})));
    CHECK_RESPONSE(c, frame(0xBEEF, 7, cat({{0x04, 0x02}, u16(0)})));

    if (CHECK(server.requests.size() == 2)) {
        CHECK(server.requests[1].unit_id == 7);
        CHECK(server.requests[1].function_code == FC::ReadInputRegisters);
    }

    // Maximum register count
    Bytes values;

    for (uint16_t i = 0; i < SPEC_MAX_READ_REGISTER_COUNT; ++i) {
        values = cat({values, u16(i)});
    }

    c.send(frame(3, 1, cat({{0x03}, u16(0), u16(SPEC_MAX_READ_REGISTER_COUNT)})));
    CHECK_RESPONSE(c, frame(3, 1, cat({{0x03, SPEC_MAX_READ_REGISTER_BYTE_COUNT}, values})));

    // The non-significant unit IDs 0 and 0xFF are passed on and echoed as well
    c.send(frame(0x0000, 0x00, cat({{0x03}, u16(1), u16(1)})));
    CHECK_RESPONSE(c, frame(0x0000, 0x00, cat({{0x03, 0x02}, u16(1)})));

    c.send(frame(0xFFFF, 0xFF, cat({{0x03}, u16(2), u16(1)})));
    CHECK_RESPONSE(c, frame(0xFFFF, 0xFF, cat({{0x03, 0x02}, u16(2)})));

    if (CHECK(server.requests.size() == 5)) {
        CHECK(server.requests[3].unit_id == 0x00);
        CHECK(server.requests[4].unit_id == 0xFF);
    }
}

static void test_read_coils(TestServer &server, uint16_t port)
{
    TestConnection c(server, port);

    // Unused bits of the last byte are cleared
    c.send(frame(1, 1, cat({{0x01}, u16(0), u16(10)})));
    CHECK_RESPONSE(c, frame(1, 1, {0x01, 0x02, 0xFF, 0x03}));

    c.send(frame(2, 1, cat({{0x02}, u16(5), u16(8)})));
    CHECK_RESPONSE(c, frame(2, 1, {0x02, 0x01, 0xFF}));

    c.send(frame(3, 1, cat({{0x02}, u16(5), u16(1)})));
    CHECK_RESPONSE(c, frame(3, 1, {0x02, 0x01, 0x01}));

    // Maximum coil count
    c.send(frame(4, 1, cat({{0x01}, u16(0), u16(SPEC_MAX_READ_COIL_COUNT)})));
    CHECK_RESPONSE(c, frame(4, 1, cat({{0x01, SPEC_MAX_READ_COIL_BYTE_COUNT}, Bytes(SPEC_MAX_READ_COIL_BYTE_COUNT, 0xFF)})));

    if (CHECK(server.requests.size() == 4)) {
        CHECK(server.requests[0].function_code == FC::ReadCoils);
        CHECK(server.requests[0].data_count == 10);
        CHECK(server.requests[1].function_code == FC::ReadDiscreteInputs);
        CHECK(server.requests[1].start_address == 5);
    }
}

static void test_address_range(TestServer &server, uint16_t port)
{
    TestConnection c(server, port);

    // The last address is accessible
    c.send(frame(1, 1, cat({{0x03}, u16(65535), u16(1)})));
    CHECK_RESPONSE(c, frame(1, 1, cat({{0x03, 0x02}, u16(65535)})));

    c.send(frame(2, 1, cat({{0x0F}, u16(65535), u16(1), {0x01, 0x01}})));
    CHECK_RESPONSE(c, frame(2, 1, cat({{0x0F}, u16(65535), u16(1)})));

    // Start address + data count must not exceed the address space
    c.send(frame(3, 1, cat({{0x03}, u16(65535), u16(2)})));
    CHECK_RESPONSE(c, frame(3, 1, {0x83, 0x02}));

    c.send(frame(4, 1, cat({{0x04}, u16(65500), u16(37)})));
    CHECK_RESPONSE(c, frame(4, 1, {0x84, 0x02}));

    c.send(frame(5, 1, cat({{0x01}, u16(65530), u16(7)})));
    CHECK_RESPONSE(c, frame(5, 1, {0x81, 0x02}));

    c.send(frame(6, 1, cat({{0x02}, u16(65530), u16(7)})));
    CHECK_RESPONSE(c, frame(6, 1, {0x82, 0x02}));

    c.send(frame(7, 1, cat({{0x0F}, u16(65535), u16(2), {0x01, 0x03}})));
    CHECK_RESPONSE(c, frame(7, 1, {0x8F, 0x02}));

    c.send(frame(8, 1, cat({{0x10}, u16(65535), u16(2), {0x04}, u16(1), u16(2)})));
    CHECK_RESPONSE(c, frame(8, 1, {0x90, 0x02}));

    CHECK(server.requests.size() == 2);
}

static void test_count_limits(TestServer &server, uint16_t port)
{
    TestConnection c(server, port);

    c.send(frame(1, 1, cat({{0x03}, u16(0), u16(0)})));
    CHECK_RESPONSE(c, frame(1, 1, {0x83, 0x03}));

    c.send(frame(2, 1, cat({{0x04}, u16(0), u16(SPEC_MAX_READ_REGISTER_COUNT + 1)})));
    CHECK_RESPONSE(c, frame(2, 1, {0x84, 0x03}));

    c.send(frame(3, 1, cat({{0x01}, u16(0), u16(0)})));
    CHECK_RESPONSE(c, frame(3, 1, {0x81, 0x03}));

    c.send(frame(4, 1, cat({{0x02}, u16(0), u16(SPEC_MAX_READ_COIL_COUNT + 1)})));
    CHECK_RESPONSE(c, frame(4, 1, {0x82, 0x03}));

    // Too short to contain a single value
    c.send(frame(5, 1, cat({{0x0F}, u16(0), u16(0), {0x00}})));
    CHECK_RESPONSE(c, frame(5, 1, {0x8F, 0x03}));

    c.send(frame(6, 1, cat({{0x10}, u16(0), u16(0), {0x00}})));
    CHECK_RESPONSE(c, frame(6, 1, {0x90, 0x03}));

    // One coil more than allowed, still fits into a frame
    uint8_t byte_count = (SPEC_MAX_WRITE_COIL_COUNT + 1 + 7) / 8;
    c.send(frame(7, 1, cat({{0x0F}, u16(0), u16(SPEC_MAX_WRITE_COIL_COUNT + 1), {byte_count}, Bytes(byte_count, 0x00)})));
    CHECK_RESPONSE(c, frame(7, 1, {0x8F, 0x03}));

    // Byte count doesn't match data count
    c.send(frame(8, 1, cat({{0x0F}, u16(0), u16(10), {0x01, 0xFF}})));
    CHECK_RESPONSE(c, frame(8, 1, {0x8F, 0x03}));

    c.send(frame(9, 1, cat({{0x10}, u16(0), u16(2), {0x03, 0x00, 0x01, 0x00}})));
    CHECK_RESPONSE(c, frame(9, 1, {0x90, 0x03}));

    CHECK(server.requests.empty());
}

static void test_frame_length_mismatch(TestServer &server, uint16_t port)
{
    TestConnection c(server, port);

    // Trailing byte
    c.send(frame(1, 1, cat({{0x03}, u16(0), u16(1), {0x00}})));
    CHECK_RESPONSE(c, frame(1, 1, {0x83, 0x03}));

    // Data count missing
    c.send(frame(2, 1, cat({{0x01}, u16(0)})));
    CHECK_RESPONSE(c, frame(2, 1, {0x81, 0x03}));

    c.send(frame(3, 1, cat({{0x05}, u16(0), u16(0xFF00), {0x00}})));
    CHECK_RESPONSE(c, frame(3, 1, {0x85, 0x03}));

    c.send(frame(4, 1, cat({{0x06}, u16(0)})));
    CHECK_RESPONSE(c, frame(4, 1, {0x86, 0x03}));

    c.send(frame(5, 1, cat({{0x16}, u16(0), u16(0xFFFF)})));
    CHECK_RESPONSE(c, frame(5, 1, {0x96, 0x03}));

    // More data than announced by the byte count
    c.send(frame(6, 1, cat({{0x0F}, u16(0), u16(8), {0x01, 0xFF, 0x00}})));
    CHECK_RESPONSE(c, frame(6, 1, {0x8F, 0x03}));

    c.send(frame(7, 1, cat({{0x10}, u16(0), u16(1), {0x02}, u16(1), {0x00}})));
    CHECK_RESPONSE(c, frame(7, 1, {0x90, 0x03}));

    CHECK(server.requests.empty());

    // The connection is still in sync
    c.send(frame(8, 1, cat({{0x03}, u16(42), u16(1)})));
    CHECK_RESPONSE(c, frame(8, 1, cat({{0x03, 0x02}, u16(42)})));
}

static void test_write_single_coil(TestServer &server, uint16_t port)
{
    TestConnection c(server, port);

    c.send(frame(1, 1, cat({{0x05}, u16(20), u16(0xFF00)})));
    CHECK_RESPONSE(c, frame(1, 1, cat({{0x05}, u16(20), u16(0xFF00)})));

    c.send(frame(2, 1, cat({{0x05}, u16(21), u16(0x0000)})));
    CHECK_RESPONSE(c, frame(2, 1, cat({{0x05}, u16(21), u16(0x0000)})));

    c.send(frame(3, 1, cat({{0x05}, u16(22), u16(0x1234)})));
    CHECK_RESPONSE(c, frame(3, 1, {0x85, 0x03}));

    if (CHECK(server.requests.size() == 2)) {
        CHECK(server.requests[0].function_code == FC::WriteMultipleCoils);
        CHECK(server.requests[0].start_address == 20);
        CHECK(server.requests[0].data_count == 1);
        CHECK(server.requests[0].data == Bytes{0x01});
        CHECK(server.requests[1].data == Bytes{0x00});
    }
}

static void test_write_single_register(TestServer &server, uint16_t port)
{
    TestConnection c(server, port);

    c.send(frame(1, 1, cat({{0x06}, u16(30), u16(0xABCD)})));
    CHECK_RESPONSE(c, frame(1, 1, cat({{0x06}, u16(30), u16(0xABCD)})));

    if (CHECK(server.requests.size() == 1)) {
        CHECK(server.requests[0].function_code == FC::WriteMultipleRegisters);
        CHECK(server.requests[0].start_address == 30);
        CHECK(server.requests[0].data_count == 1);
        CHECK(host_registers(server.requests[0].data) == std::vector<uint16_t>{0xABCD});
    }
}

static void test_write_multiple_registers(TestServer &server, uint16_t port)
{
    TestConnection c(server, port);

    c.send(frame(1, 1, cat({{0x10}, u16(40), u16(2), {0x04}, u16(0x1234), u16(0xABCD)})));
    CHECK_RESPONSE(c, frame(1, 1, cat({{0x10}, u16(40), u16(2)})));

    // Maximum register count, every value is checked
    std::vector<uint16_t> expected_registers;
    Bytes values;

    for (uint16_t i = 0; i < SPEC_MAX_WRITE_REGISTER_COUNT; ++i) {
        expected_registers.push_back(static_cast<uint16_t>(0x0100 + i * 3));
        values = cat({values, u16(expected_registers.back())});
    }

    c.send(frame(2, 1, cat({{0x10}, u16(0), u16(SPEC_MAX_WRITE_REGISTER_COUNT), {SPEC_MAX_WRITE_REGISTER_BYTE_COUNT}, values})));
    CHECK_RESPONSE(c, frame(2, 1, cat({{0x10}, u16(0), u16(SPEC_MAX_WRITE_REGISTER_COUNT)})));

    if (CHECK(server.requests.size() == 2)) {
        CHECK(server.requests[0].function_code == FC::WriteMultipleRegisters);
        CHECK(server.requests[0].start_address == 40);
        CHECK(server.requests[0].data_count == 2);
        CHECK(host_registers(server.requests[0].data) == (std::vector<uint16_t>{0x1234, 0xABCD}));
        CHECK(server.requests[1].data_count == SPEC_MAX_WRITE_REGISTER_COUNT);
        CHECK(host_registers(server.requests[1].data) == expected_registers);
    }
}

static void test_write_multiple_coils(TestServer &server, uint16_t port)
{
    TestConnection c(server, port);

    // Unused bits of the last byte should be zero-filled (Application Protocol
    // 6.11). A client that sets them is tolerated, they are cleared before
    // being passed to the callback
    c.send(frame(1, 1, cat({{0x0F}, u16(50), u16(10), {0x02, 0xFF, 0xFF}})));
    CHECK_RESPONSE(c, frame(1, 1, cat({{0x0F}, u16(50), u16(10)})));

    // Maximum coil count
    c.send(frame(2, 1, cat({{0x0F}, u16(0), u16(SPEC_MAX_WRITE_COIL_COUNT), {SPEC_MAX_WRITE_COIL_BYTE_COUNT}, Bytes(SPEC_MAX_WRITE_COIL_BYTE_COUNT, 0xA5)})));
    CHECK_RESPONSE(c, frame(2, 1, cat({{0x0F}, u16(0), u16(SPEC_MAX_WRITE_COIL_COUNT)})));

    if (CHECK(server.requests.size() == 2)) {
        CHECK(server.requests[0].function_code == FC::WriteMultipleCoils);
        CHECK(server.requests[0].start_address == 50);
        CHECK(server.requests[0].data_count == 10);
        CHECK(server.requests[0].data == (Bytes{0xFF, 0x03}));
        CHECK(server.requests[1].data == Bytes(SPEC_MAX_WRITE_COIL_BYTE_COUNT, 0xA5));
    }
}

static void test_mask_write_register(TestServer &server, uint16_t port)
{
    TestConnection c(server, port);

    // The high and low byte of each mask differ, to detect a missing byte swap
    c.send(frame(1, 1, cat({{0x16}, u16(60), u16(0xF0E1), u16(0x0A1B)})));
    CHECK_RESPONSE(c, frame(1, 1, cat({{0x16}, u16(60), u16(0xF0E1), u16(0x0A1B)})));

    if (CHECK(server.requests.size() == 1)) {
        CHECK(server.requests[0].function_code == FC::MaskWriteRegister);
        CHECK(server.requests[0].start_address == 60);
        CHECK(server.requests[0].data_count == 2);
        CHECK(host_registers(server.requests[0].data) == (std::vector<uint16_t>{0xF0E1, 0x0A1B}));
    }
}

static void test_unsupported_function_code(TestServer &server, uint16_t port)
{
    TestConnection c(server, port);

    c.send(frame(1, 1, {0x07}));
    CHECK_RESPONSE(c, frame(1, 1, {0x87, 0x01}));

    c.send(frame(2, 1, {0x2B, 0x0E, 0x01, 0x00}));
    CHECK_RESPONSE(c, frame(2, 1, {0xAB, 0x01}));

    CHECK(server.requests.empty());

    c.send(frame(3, 1, cat({{0x03}, u16(0), u16(1)})));
    CHECK_RESPONSE(c, frame(3, 1, cat({{0x03, 0x02}, u16(0)})));
}

static void test_callback_exception(TestServer &server, uint16_t port)
{
    TestConnection c(server, port);

    server.exception_code = EC::ServerDeviceBusy;
    c.send(frame(1, 1, cat({{0x03}, u16(0), u16(1)})));
    CHECK_RESPONSE(c, frame(1, 1, {0x83, 0x06}));

    server.exception_code = EC::IllegalDataAddress;
    c.send(frame(2, 1, cat({{0x06}, u16(0), u16(1)})));
    CHECK_RESPONSE(c, frame(2, 1, {0x86, 0x02}));

    server.exception_code = EC::GatewayPathUnavailable;
    c.send(frame(3, 9, cat({{0x0F}, u16(0), u16(1), {0x01, 0x01}})));
    CHECK_RESPONSE(c, frame(3, 9, {0x8F, 0x0A}));

    CHECK(server.requests.size() == 3);

    // The values of a failed read are not processed, neither are the unused
    // bits masked nor is the byte order converted. The callback fills the
    // buffer, it stays allocated until the next request on this connection
    server.exception_code = EC::ServerDeviceFailure;

    c.send(frame(4, 1, cat({{0x01}, u16(0), u16(10)})));
    CHECK_RESPONSE(c, frame(4, 1, {0x81, 0x04}));

    if (CHECK(server.requests.size() == 4)) {
        CHECK(raw_bytes(server.requests[3].data_values, 2) == (Bytes{0xFF, 0xFF}));
    }

    c.send(frame(5, 1, cat({{0x02}, u16(0), u16(10)})));
    CHECK_RESPONSE(c, frame(5, 1, {0x82, 0x04}));

    if (CHECK(server.requests.size() == 5)) {
        CHECK(raw_bytes(server.requests[4].data_values, 2) == (Bytes{0xFF, 0xFF}));
    }

    c.send(frame(6, 1, cat({{0x03}, u16(0x0102), u16(2)})));
    CHECK_RESPONSE(c, frame(6, 1, {0x83, 0x04}));

    if (CHECK(server.requests.size() == 6)) {
        CHECK(raw_bytes(server.requests[5].data_values, 4) == host_bytes({0x0102, 0x0103}));
    }

    c.send(frame(7, 1, cat({{0x04}, u16(0x0102), u16(2)})));
    CHECK_RESPONSE(c, frame(7, 1, {0x84, 0x04}));

    if (CHECK(server.requests.size() == 7)) {
        CHECK(raw_bytes(server.requests[6].data_values, 4) == host_bytes({0x0102, 0x0103}));
    }
}

static void test_force_timeout(TestServer &server, uint16_t port)
{
    TestConnection c(server, port);

    // SPEC DEVIATION: A request that is received without a communication
    // error has to be answered with a normal or an exception response
    // (Application Protocol 7). ForceTimeout lets the request callback
    // suppress the response, e.g. to emulate an unresponsive device
    server.exception_code = EC::ForceTimeout;
    c.send(frame(1, 1, cat({{0x03}, u16(0), u16(1)})));
    CHECK(c.silent());

    // The connection stays usable and only the second request is answered
    server.exception_code = EC::Success;
    c.send(frame(2, 1, cat({{0x03}, u16(0), u16(1)})));
    CHECK_RESPONSE(c, frame(2, 1, cat({{0x03, 0x02}, u16(0)})));

    CHECK(server.requests.size() == 2);
}

static void test_protocol_errors(TestServer &server, uint16_t port)
{
    // SPEC DEVIATION: A request with a protocol ID other than 0 has to be
    // discarded (Implementation Guide 4.4.2.2). Mixed protocol devices have
    // never been observed, therefore the server treats it as a protocol error
    // and closes the connection instead
    {
        TestConnection c(server, port);
        c.send(frame_raw(1, 1, 6, 1, cat({{0x03}, u16(0), u16(1)})));
        CHECK(c.closed_without_response());
    }

    {
        TestConnection c(server, port);
        c.send(frame_raw(1, 0xFFFF, 6, 1, cat({{0x06}, u16(0), u16(1)})));
        CHECK(c.closed_without_response());
    }

    // An invalid frame length breaks the framing
    {
        TestConnection c(server, port);
        c.send(frame_raw(1, 0, 0, 1, {}));
        CHECK(c.closed_without_response());
    }

    {
        TestConnection c(server, port);
        c.send(frame_raw(1, 0, 1, 1, {}));
        CHECK(c.closed_without_response());
    }

    {
        TestConnection c(server, port);
        c.send(frame_raw(1, 0, SPEC_MAX_MBAP_LENGTH + 1, 1, {}));
        CHECK(c.closed_without_response());
    }

    {
        TestConnection c(server, port);
        c.send(frame_raw(1, 0, UINT16_MAX, 1, {}));
        CHECK(c.closed_without_response());
    }

    // An unsupported protocol ID combined with an invalid frame length
    {
        TestConnection c(server, port);
        c.send(frame_raw(1, 1, 0, 1, {}));
        CHECK(c.closed_without_response());
    }

    CHECK(server.count_disconnect_reasons(TFModbusTCPServerDisconnectReason::ProtocolError) == 7);

    // The longest valid frame length is accepted
    {
        TestConnection c(server, port);
        c.send(frame(2, 1, cat({{0x03}, Bytes(SPEC_MAX_PDU_LENGTH - 1, 0x00)})));
        CHECK_RESPONSE(c, frame(2, 1, {0x83, 0x03}));
    }

    CHECK(server.requests.empty());
}

static void test_partial_requests(TestServer &server, uint16_t port)
{
    Bytes request_a = frame(1, 1, cat({{0x03}, u16(10), u16(1)}));
    Bytes request_b = frame(2, 1, cat({{0x03}, u16(20), u16(1)}));

    TestConnection a(server, port);
    TestConnection b(server, port);

    // A complete header without payload must not block other clients
    a.send(Bytes(request_a.begin(), request_a.begin() + SPEC_MBAP_HEADER_LENGTH));
    CHECK(a.silent(50_ms));

    b.send(request_b);
    CHECK_RESPONSE(b, frame(2, 1, cat({{0x03, 0x02}, u16(20)})));

    a.send(Bytes(request_a.begin() + SPEC_MBAP_HEADER_LENGTH, request_a.end()));
    CHECK_RESPONSE(a, frame(1, 1, cat({{0x03, 0x02}, u16(10)})));

    // Incomplete header
    a.send(Bytes(request_a.begin(), request_a.begin() + 3));
    CHECK(a.silent(50_ms));
    a.send(Bytes(request_a.begin() + 3, request_a.end()));
    CHECK_RESPONSE(a, frame(1, 1, cat({{0x03, 0x02}, u16(10)})));

    // Every byte separately
    b.send_bytewise(request_b);
    CHECK_RESPONSE(b, frame(2, 1, cat({{0x03, 0x02}, u16(20)})));
}

static void test_pipelined_requests(TestServer &server, uint16_t port)
{
    TestConnection c(server, port);

    c.send(cat({frame(1, 1, cat({{0x03}, u16(1), u16(1)})),
                frame(2, 1, cat({{0x04}, u16(2), u16(1)})),
                frame(3, 1, cat({{0x06}, u16(3), u16(0x0303)}))}));

    CHECK_RESPONSE(c, frame(1, 1, cat({{0x03, 0x02}, u16(1)})));
    CHECK_RESPONSE(c, frame(2, 1, cat({{0x04, 0x02}, u16(2)})));
    CHECK_RESPONSE(c, frame(3, 1, cat({{0x06}, u16(3), u16(0x0303)})));
}

static void test_peer_disconnect(TestServer &server, uint16_t port)
{
    {
        TestConnection c(server, port);
        c.send(frame(1, 1, cat({{0x03}, u16(0), u16(1)})));
        CHECK_RESPONSE(c, frame(1, 1, cat({{0x03, 0x02}, u16(0)})));
    }

    // Disconnect while the payload is still missing
    {
        TestConnection c(server, port);
        c.send(frame_raw(2, 0, 6, 1, {}));
        CHECK(c.silent(50_ms));
    }

    server.pump(50_ms);

    CHECK(server.count_disconnect_reasons(TFModbusTCPServerDisconnectReason::DisconnectedByPeer) == 2);
    CHECK(server.disconnect_reasons.size() == 2);
}

static void test_network_byte_order(TestServer &, uint16_t)
{
    TestServer server(TFModbusTCPByteOrder::Network);

    if (!CHECK(server.start())) {
        return;
    }

    TestConnection c(server, server.get_port());

    // Register values are passed through unmodified in both directions
    uint16_t read_values[2] = {0x0102, 0x0103};
    Bytes read_bytes(4);
    memcpy(read_bytes.data(), read_values, sizeof(read_values));

    c.send(frame(1, 1, cat({{0x03}, u16(0x0102), u16(2)})));
    CHECK_RESPONSE(c, frame(1, 1, cat({{0x03, 0x04}, read_bytes})));

    c.send(frame(2, 1, cat({{0x10}, u16(0), u16(2), {0x04}, u16(0x1234), u16(0xABCD)})));
    CHECK_RESPONSE(c, frame(2, 1, cat({{0x10}, u16(0), u16(2)})));

    c.send(frame(3, 1, cat({{0x06}, u16(0), u16(0xABCD)})));
    CHECK_RESPONSE(c, frame(3, 1, cat({{0x06}, u16(0), u16(0xABCD)})));

    c.send(frame(4, 1, cat({{0x16}, u16(0), u16(0xF0E1), u16(0x0A1B)})));
    CHECK_RESPONSE(c, frame(4, 1, cat({{0x16}, u16(0), u16(0xF0E1), u16(0x0A1B)})));

    if (CHECK(server.requests.size() == 4)) {
        CHECK(server.requests[1].data == (Bytes{0x12, 0x34, 0xAB, 0xCD}));
        CHECK(server.requests[2].data == (Bytes{0xAB, 0xCD}));
        CHECK(server.requests[3].data == (Bytes{0xF0, 0xE1, 0x0A, 0x1B}));
    }
}

static void run(const char *name, void (*test)(TestServer &, uint16_t), TestServer &server, uint16_t port)
{
    int previous_failure_count = failure_count;

    printf("TEST %s\n", name);

    server.requests.clear();
    server.disconnect_reasons.clear();
    server.exception_code = EC::Success;

    test(server, port);

    // Let the server notice the connections closed by the test
    server.pump(20_ms);

    printf("%s %s\n", failure_count == previous_failure_count ? "PASS" : "FAIL", name);
}

#define RUN(test) run(#test, test, server, port)

int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);

    unsigned long port_arg = argc > 1 ? strtoul(argv[1], nullptr, 10) : 0;

    if (argc > 1 && (port_arg == 0 || port_arg >= UINT16_MAX)) {
        printf("invalid port: %s\n", argv[1]);
        return 1;
    }

    TestServer server(TFModbusTCPByteOrder::Host);

    if (!server.start(static_cast<uint16_t>(port_arg))) {
        printf("could not start server on port %lu: %s\n", port_arg, strerror(errno));
        return 1;
    }

    uint16_t port = server.get_port();

    RUN(test_read_registers);
    RUN(test_read_coils);
    RUN(test_address_range);
    RUN(test_count_limits);
    RUN(test_frame_length_mismatch);
    RUN(test_write_single_coil);
    RUN(test_write_single_register);
    RUN(test_write_multiple_registers);
    RUN(test_write_multiple_coils);
    RUN(test_mask_write_register);
    RUN(test_unsupported_function_code);
    RUN(test_callback_exception);
    RUN(test_force_timeout);
    RUN(test_protocol_errors);
    RUN(test_partial_requests);
    RUN(test_pipelined_requests);
    RUN(test_peer_disconnect);
    RUN(test_network_byte_order);

    printf("%d of %d checks failed\n", failure_count, check_count);

    return failure_count == 0 ? 0 : 1;
}
