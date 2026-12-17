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

// Self-checking test for the TFRCTPowerClient wire protocol handling and the
// TFRCTPowerClientPool. The client connects to a fake server that runs
// in-process on an OS-assigned loopback port and answers with raw frames over
// plain sockets. Exits with 0 if all checks passed, 1 otherwise.
//
// A frame starts with '+', followed by command, length, payload and a
// CRC-16/CCITT-FALSE over command, length and payload, padded with a zero byte
// if their number is odd. The length is 2 bytes for a long response. A '+' or
// '-' within the frame is escaped by a preceding '-'.
//
// Usage: ./test_rct_power_protocol

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <algorithm>
#include <deque>
#include <functional>
#include <initializer_list>
#include <string>
#include <vector>
#include <TFTools/Micros.h>

#include "../src/TFNetwork.h"
#include "../src/TFRCTPowerClient.h"
#include "../src/TFRCTPowerClientPool.h"

using TR = TFRCTPowerClientTransactionResult;
using CR = TFGenericTCPClientConnectResult;
using DR = TFGenericTCPClientDisconnectReason;
using CS = TFGenericTCPClientConnectionStatus;
using Level = TFGenericTCPClientPoolShareLevel;
using Bytes = std::vector<uint8_t>;

extern bool tf_network_test_log_muted;

static int check_count = 0;
static int failure_count = 0;

#define CHECK(...) check((__VA_ARGS__), #__VA_ARGS__, __LINE__)
#define EXPECT_REQUEST(...) expect_request(__LINE__, __VA_ARGS__)
#define CHECK_RESULT(...) check_result(__LINE__, __VA_ARGS__)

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

static Bytes u32(uint32_t value)
{
    return {static_cast<uint8_t>(value >> 24), static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)};
}

static Bytes cat(std::initializer_list<Bytes> parts)
{
    Bytes result;

    for (const Bytes &part : parts) {
        result.insert(result.end(), part.begin(), part.end());
    }

    return result;
}

// Big-endian IEEE 754 representation
static Bytes f32(float value)
{
    uint32_t bits;

    memcpy(&bits, &value, sizeof(bits));

    return u32(bits);
}

static float bits_to_f32(uint32_t bits)
{
    float value;

    memcpy(&value, &bits, sizeof(value));

    return value;
}

static bool same_bits(float a, float b)
{
    return memcmp(&a, &b, sizeof(a)) == 0;
}

// CRC-16/CCITT-FALSE, deliberately independent of the client implementation
static uint16_t crc16(const Bytes &bytes)
{
    uint16_t crc = 0xFFFF;

    for (uint8_t byte : bytes) {
        crc ^= static_cast<uint16_t>(byte << 8);

        for (int i = 0; i < 8; ++i) {
            crc = (crc & 0x8000) != 0 ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : static_cast<uint16_t>(crc << 1);
        }
    }

    return crc;
}

static Bytes escape(const Bytes &bytes)
{
    Bytes result;

    for (uint8_t byte : bytes) {
        if (byte == '+' || byte == '-') {
            result.push_back('-');
        }

        result.push_back(byte);
    }

    return result;
}

// Header of a frame, the length is 2 bytes for a long response
static Bytes header(uint8_t command, const Bytes &payload)
{
    if (command == 6) {
        return cat({{command}, u16(static_cast<uint16_t>(payload.size()))});
    }

    return {command, static_cast<uint8_t>(payload.size())};
}

// Spec checksum, an odd number of bytes is padded with a zero byte
static uint16_t frame_crc16(const Bytes &bytes)
{
    Bytes padded = bytes;

    if (padded.size() % 2 != 0) {
        padded.push_back(0x00);
    }

    return crc16(padded);
}

// Frame with an explicit checksum
static Bytes frame_raw(uint8_t command, const Bytes &payload, uint16_t checksum)
{
    return cat({{'+'}, escape(cat({header(command, payload), payload, u16(checksum)}))});
}

static Bytes frame(uint8_t command, const Bytes &payload)
{
    return frame_raw(command, payload, frame_crc16(cat({header(command, payload), payload})));
}

static Bytes read_request(uint32_t id)
{
    return frame(1, u32(id));
}

static Bytes response(uint32_t id, const Bytes &value)
{
    return frame(5, cat({u32(id), value}));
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

static uint16_t port = 0;
static int listen_fd = -1;

struct Result
{
    size_t count = 0;
    TR result = TR::Success;
    float value = 0;
};

// Fake server side of one connection. Ticking is delegated, so that the same
// fixture works for a plain client and a pool
class Peer
{
public:
    Peer(std::function<void()> &&tick_) : tick(std::move(tick_)) {}

    ~Peer()
    {
        close_peer();
    }

    void poll()
    {
        tick();

        if (fd < 0) {
            fd = accept(listen_fd, nullptr, nullptr);

            if (fd >= 0) {
                ++accept_count;
            }
        }

        while (fd >= 0 && !closed) {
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

    // Requests are always read requests of fixed length
    bool receive_request(const Bytes &expected, Bytes &request)
    {
        return wait([&]() {
            if (rx.size() < expected.size()) {
                return false;
            }

            request.assign(rx.begin(), rx.begin() + expected.size());
            rx.erase(rx.begin(), rx.begin() + expected.size());
            return true;
        });
    }

    // True if the client didn't send anything
    bool no_request(micros_t duration = 50_ms)
    {
        pump(duration);

        return rx.empty();
    }

    void respond(const Bytes &bytes)
    {
        if (send(fd, bytes.data(), bytes.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(bytes.size())) {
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

    // Lets the client process a large response while it is sent, so that the
    // socket buffers can't fill up
    void respond_chunked(const Bytes &bytes)
    {
        const size_t chunk_size = 4096;

        for (size_t offset = 0; offset < bytes.size(); offset += chunk_size) {
            respond(Bytes(bytes.begin() + offset, bytes.begin() + std::min(bytes.size(), offset + chunk_size)));
            poll();
        }
    }

    void close_peer()
    {
        if (fd >= 0) {
            close(fd);
            fd = -1;
        }

        rx.clear();
        closed = false;
    }

    int fd = -1;
    size_t accept_count = 0;
    Bytes rx;
    bool closed = false;

private:
    std::function<void()> tick;
};

class Fixture
{
public:
    Fixture() : peer([this]() { client.tick(); }) {}

    ~Fixture()
    {
        client.disconnect();
    }

    bool connect()
    {
        client.connect("127.0.0.1", port,
        [this](CR result, int) {
            connect_results.push_back(result);
        },
        [this](DR reason, int) {
            disconnect_reasons.push_back(reason);
        });

        return peer.wait([this]() { return !connect_results.empty() && peer.fd >= 0; })
            && connect_results == std::vector<CR>{CR::Connected};
    }

    Result &read(uint32_t id, micros_t timeout = 1_s)
    {
        results.emplace_back();
        Result &result = results.back();

        client.read_float(id, timeout, [&result](TR transaction_result, float value) {
            ++result.count;
            result.result = transaction_result;
            result.value  = value;
        });

        return result;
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

    TFRCTPowerClient client;
    Peer peer;
    std::vector<CR> connect_results;
    std::vector<DR> disconnect_reasons;
    std::deque<Result> results; // deque keeps references stable
};

static void expect_request(int line, Peer &peer, uint32_t id)
{
    Bytes expected = read_request(id);
    Bytes actual;

    ++check_count;

    if (!peer.receive_request(expected, actual)) {
        ++failure_count;
        printf("FAIL line %d: no request\n  expected: %s\n", line, hex(expected).c_str());
    }
    else if (actual != expected) {
        ++failure_count;
        printf("FAIL line %d: unexpected request\n  expected: %s\n  actual:   %s\n", line, hex(expected).c_str(), hex(actual).c_str());
    }
}

static void check_result(int line, Peer &peer, const Result &r, TR expected)
{
    ++check_count;

    if (!peer.wait([&r]() { return r.count > 0; })) {
        ++failure_count;
        printf("FAIL line %d: no result, expected %s\n", line, get_tf_rct_power_client_transaction_result_name(expected));
    }
    else if (r.count != 1 || r.result != expected) {
        ++failure_count;
        printf("FAIL line %d: result %s (count=%zu), expected %s\n", line,
               get_tf_rct_power_client_transaction_result_name(r.result), r.count,
               get_tf_rct_power_client_transaction_result_name(expected));
    }
}

static void test_crc()
{
    // Check value of CRC-16/CCITT-FALSE
    CHECK(crc16({'1', '2', '3', '4', '5', '6', '7', '8', '9'}) == 0x29B1);
}

static void test_read()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    Result &r1 = f.read(0x12345678);
    EXPECT_REQUEST(f.peer, 0x12345678);
    f.peer.respond(response(0x12345678, f32(1.5f)));
    CHECK_RESULT(f.peer, r1, TR::Success);
    CHECK(same_bits(r1.value, 1.5f));

    Result &r2 = f.read(0x0000ABCD);
    EXPECT_REQUEST(f.peer, 0x0000ABCD);
    f.peer.respond(response(0x0000ABCD, f32(-273.15f)));
    CHECK_RESULT(f.peer, r2, TR::Success);
    CHECK(same_bits(r2.value, -273.15f));

    CHECK(f.client.get_connection_status() == CS::Connected);
    CHECK(f.disconnect_reasons.empty());
}

static void test_serialization()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    Result &a = f.read(1);
    Result &b = f.read(2);

    // Only one request is on the wire at a time
    EXPECT_REQUEST(f.peer, 1);
    CHECK(f.peer.no_request());

    f.peer.respond(response(1, f32(10)));
    CHECK_RESULT(f.peer, a, TR::Success);
    CHECK(b.count == 0);

    EXPECT_REQUEST(f.peer, 2);
    f.peer.respond(response(2, f32(20)));
    CHECK_RESULT(f.peer, b, TR::Success);
    CHECK(same_bits(a.value, 10) && same_bits(b.value, 20));
}

static void test_escaping()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    // Escaped bytes in the request
    uint32_t id = 0x2B2D0001;
    Result &r1 = f.read(id);
    EXPECT_REQUEST(f.peer, id);
    CHECK(read_request(id).size() > 1 + 8);

    // Escaped bytes in the response value
    f.peer.respond(response(id, u32(0x2B00002D)));
    CHECK_RESULT(f.peer, r1, TR::Success);
    CHECK(same_bits(r1.value, bits_to_f32(0x2B00002D)));

    // Consecutive escaped bytes in the response
    uint32_t consecutive_id = 0x012D2B2D;
    Result &r2 = f.read(consecutive_id);
    EXPECT_REQUEST(f.peer, consecutive_id);
    f.peer.respond(response(consecutive_id, u32(0x2D2D2B2B)));
    CHECK_RESULT(f.peer, r2, TR::Success);
    CHECK(same_bits(r2.value, bits_to_f32(0x2D2D2B2B)));

    // A response that ends with an escaped byte doesn't hide the start of the next one
    Bytes ending_value;
    uint32_t ending_id = 0;

    for (uint32_t candidate = 1; candidate < 0x10000; ++candidate) {
        ending_value = u32(candidate);

        Bytes body = cat({{5, 8}, u32(3), ending_value});

        if (crc16(body) % 256 == '-') {
            ending_id = 3;
            break;
        }
    }

    if (CHECK(ending_id != 0)) {
        Result &r3 = f.read(ending_id);
        EXPECT_REQUEST(f.peer, ending_id);
        Bytes ending_response = response(ending_id, ending_value);
        CHECK(ending_response[ending_response.size() - 2] == '-' && ending_response.back() == '-');
        f.peer.respond(ending_response);
        CHECK_RESULT(f.peer, r3, TR::Success);

        Result &r4 = f.read(4);
        EXPECT_REQUEST(f.peer, 4);
        f.peer.respond(response(4, f32(4)));
        CHECK_RESULT(f.peer, r4, TR::Success);
        CHECK(same_bits(r4.value, 4));
    }

    // An escape byte and the byte it escapes can be received separately
    uint32_t split_id = 0x2B2D2B2D;
    Result &r5 = f.read(split_id);
    EXPECT_REQUEST(f.peer, split_id);
    Bytes split_response = response(split_id, u32(0x2D2B2D2B));
    std::vector<size_t> split_offsets;

    for (size_t i = 1; i < split_response.size(); ++i) {
        if (split_response[i] == '-') {
            split_offsets.push_back(i + 1);
            ++i;
        }
    }

    CHECK(split_offsets.size() >= 8);
    CHECK(split_offsets.back() < split_response.size());

    size_t offset = 0;

    for (size_t split_offset : split_offsets) {
        f.peer.respond(Bytes(split_response.begin() + offset, split_response.begin() + split_offset));
        f.peer.pump(5_ms);
        offset = split_offset;
    }

    CHECK(r5.count == 0);
    f.peer.respond(Bytes(split_response.begin() + offset, split_response.end()));
    CHECK_RESULT(f.peer, r5, TR::Success);
    CHECK(same_bits(r5.value, bits_to_f32(0x2D2B2D2B)));

    CHECK(f.disconnect_reasons.empty());
}

static void test_framing()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    // Bytes before the start byte are ignored, an escaped '+' is not a start byte
    Result &r1 = f.read(1);
    EXPECT_REQUEST(f.peer, 1);
    f.peer.respond(cat({{'x', '-', '+', 0x05, 0x08}, response(1, f32(1))}));
    CHECK_RESULT(f.peer, r1, TR::Success);
    CHECK(same_bits(r1.value, 1));

    // Frames with another command or a length too short for an ID are skipped
    Result &r2 = f.read(2);
    EXPECT_REQUEST(f.peer, 2);
    f.peer.respond(cat({frame(0x45, cat({u32(2), f32(99)})), frame(5, {0x00, 0x00, 0x00}), response(2, f32(2))}));
    CHECK_RESULT(f.peer, r2, TR::Success);
    CHECK(same_bits(r2.value, 2));

    // A response for another ID is ignored
    Result &r3 = f.read(3);
    EXPECT_REQUEST(f.peer, 3);
    f.peer.respond(response(33, f32(33)));
    f.peer.pump(50_ms);
    CHECK(r3.count == 0);
    f.peer.respond(response(3, f32(3)));
    CHECK_RESULT(f.peer, r3, TR::Success);
    CHECK(same_bits(r3.value, 3));

    // A start byte within an incomplete frame starts a new frame
    Result &r4 = f.read(4);
    EXPECT_REQUEST(f.peer, 4);
    Bytes truncated = response(4, f32(44));
    truncated.resize(6);
    f.peer.respond(cat({truncated, response(4, f32(4))}));
    CHECK_RESULT(f.peer, r4, TR::Success);
    CHECK(same_bits(r4.value, 4));

    // Every byte separately
    Result &r5 = f.read(5);
    EXPECT_REQUEST(f.peer, 5);
    f.peer.respond_bytewise(response(5, f32(5)));
    CHECK_RESULT(f.peer, r5, TR::Success);
    CHECK(same_bits(r5.value, 5));

    // An unsolicited response is ignored
    f.peer.respond(response(6, f32(6)));
    f.peer.pump(50_ms);

    Result &r7 = f.read(7);
    EXPECT_REQUEST(f.peer, 7);
    f.peer.respond(response(7, f32(7)));
    CHECK_RESULT(f.peer, r7, TR::Success);
    CHECK(same_bits(r7.value, 7));

    CHECK(f.client.get_connection_status() == CS::Connected);
    CHECK(f.disconnect_reasons.empty());
}

static void test_checksum_mismatch()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    Bytes body = cat({{5, 8}, u32(1), f32(1)});
    Result &r1 = f.read(1);
    EXPECT_REQUEST(f.peer, 1);
    f.peer.respond(frame_raw(5, cat({u32(1), f32(1)}), static_cast<uint16_t>(crc16(body) ^ 0x0100)));
    CHECK_RESULT(f.peer, r1, TR::ChecksumMismatch);
    CHECK(isnan(r1.value));

    // The connection is still usable
    Result &r2 = f.read(2);
    EXPECT_REQUEST(f.peer, 2);
    f.peer.respond(response(2, f32(2)));
    CHECK_RESULT(f.peer, r2, TR::Success);
    CHECK(same_bits(r2.value, 2));
    CHECK(f.disconnect_reasons.empty());
}

static void test_spec_examples()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    // Request examples from the serial protocol document v1.14
    Result &r1 = f.read(0x400F015B);
    Bytes battery_request;
    Bytes expected_battery_request = {0x2B, 0x01, 0x04, 0x40, 0x0F, 0x01, 0x5B, 0x58, 0xB4};
    CHECK(f.peer.receive_request(expected_battery_request, battery_request));
    CHECK(battery_request == expected_battery_request);

    // A frame can be preceded by one zero byte
    f.peer.respond(cat({{0x00}, response(0x400F015B, f32(-123.5f))}));
    CHECK_RESULT(f.peer, r1, TR::Success);
    CHECK(same_bits(r1.value, -123.5f));

    Result &r2 = f.read(0xDB2D69AE);
    Bytes inverter_request;
    Bytes expected_inverter_request = {0x2B, 0x01, 0x04, 0xDB, 0x2D, 0x2D, 0x69, 0xAE, 0x55, 0xAB};
    CHECK(f.peer.receive_request(expected_inverter_request, inverter_request));
    CHECK(inverter_request == expected_inverter_request);
    f.peer.respond(response(0xDB2D69AE, f32(692.671875f)));
    CHECK_RESULT(f.peer, r2, TR::Success);
    CHECK(same_bits(r2.value, 692.671875f));

    // Check value of the CRC for an odd number of bytes from the document
    CHECK(frame_crc16({0x02, 0x05, 0x3E, 0x21, 0x5F, 0x90, 0x55}) == crc16({0x02, 0x05, 0x3E, 0x21, 0x5F, 0x90, 0x55, 0x00}));
}

static void test_length_mismatch()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    // A value with an odd number of bytes is checked with a padded CRC. A
    // checksum mismatch would be reported, if the padding was missing
    Result &r1 = f.read(1);
    EXPECT_REQUEST(f.peer, 1);
    f.peer.respond(response(1, {0x2A}));
    CHECK_RESULT(f.peer, r1, TR::LengthMismatch);
    CHECK(isnan(r1.value));

    Result &r2 = f.read(2);
    EXPECT_REQUEST(f.peer, 2);
    f.peer.respond(response(2, {0x00, 0x2A}));
    CHECK_RESULT(f.peer, r2, TR::LengthMismatch);

    Result &r3 = f.read(3);
    EXPECT_REQUEST(f.peer, 3);
    f.peer.respond(response(3, Bytes(8, 'x')));
    CHECK_RESULT(f.peer, r3, TR::LengthMismatch);

    // A long response is never a float, even with 4 value bytes
    Result &r4 = f.read(4);
    EXPECT_REQUEST(f.peer, 4);
    f.peer.respond(frame(6, cat({u32(4), f32(4)})));
    CHECK_RESULT(f.peer, r4, TR::LengthMismatch);

    // A long response with more data than fits the receive buffer
    Result &r5 = f.read(5);
    EXPECT_REQUEST(f.peer, 5);
    f.peer.respond(frame(6, cat({u32(5), Bytes(300, 'y')})));
    CHECK_RESULT(f.peer, r5, TR::LengthMismatch);

    // The CRC is still checked first
    Bytes body = cat({{5, 5}, u32(6), {0x2A}, {0x00}});
    Result &r6 = f.read(6);
    EXPECT_REQUEST(f.peer, 6);
    f.peer.respond(frame_raw(5, cat({u32(6), {0x2A}}), static_cast<uint16_t>(crc16(body) ^ 0x0001)));
    CHECK_RESULT(f.peer, r6, TR::ChecksumMismatch);

    // The connection is still usable
    Result &r7 = f.read(7);
    EXPECT_REQUEST(f.peer, 7);
    f.peer.respond(response(7, f32(7)));
    CHECK_RESULT(f.peer, r7, TR::Success);
    CHECK(same_bits(r7.value, 7));
    CHECK(f.disconnect_reasons.empty());
}

static void test_length_limits()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    // The shortest response only contains an ID
    Result &r1 = f.read(1);
    EXPECT_REQUEST(f.peer, 1);
    f.peer.respond(response(1, {}));
    CHECK_RESULT(f.peer, r1, TR::LengthMismatch);

    // The longest response with a 1 byte length
    Result &r2 = f.read(2);
    EXPECT_REQUEST(f.peer, 2);
    f.peer.respond(response(2, Bytes(UINT8_MAX - 4, 'y')));
    CHECK_RESULT(f.peer, r2, TR::LengthMismatch);

    // A long response that is too short for an ID is skipped, the shortest
    // long response only contains an ID
    Result &r3 = f.read(3);
    EXPECT_REQUEST(f.peer, 3);
    f.peer.respond(cat({frame(6, {0x00, 0x00, 0x00}), frame(6, u32(3))}));
    CHECK_RESULT(f.peer, r3, TR::LengthMismatch);

    // The longest long response. The CRC only matches, if both length bytes
    // are used. The debug log would contain one line per received byte
    Result &r4 = f.read(4);
    EXPECT_REQUEST(f.peer, 4);
    tf_network_test_log_muted = true;
    f.peer.respond_chunked(frame(6, cat({u32(4), Bytes(UINT16_MAX - 4, 'y')})));
    CHECK_RESULT(f.peer, r4, TR::LengthMismatch);
    tf_network_test_log_muted = false;

    // The connection is still in sync
    Result &r5 = f.read(5);
    EXPECT_REQUEST(f.peer, 5);
    f.peer.respond(response(5, f32(5)));
    CHECK_RESULT(f.peer, r5, TR::Success);
    CHECK(same_bits(r5.value, 5));
    CHECK(f.disconnect_reasons.empty());
}

static const Bytes bootloader_magic_number = {0x50, 0xF7, 0x05, 0xAB};

static void test_bootloader()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    // The pending and all scheduled transactions are finished immediately
    Result &pending = f.read(1);
    EXPECT_REQUEST(f.peer, 1);
    Result &scheduled = f.read(2);
    f.peer.respond_bytewise(bootloader_magic_number);
    CHECK_RESULT(f.peer, pending, TR::BootloaderActive);
    CHECK_RESULT(f.peer, scheduled, TR::BootloaderActive);
    CHECK(isnan(pending.value) && isnan(scheduled.value));

    // New transactions are rejected and nothing is sent
    Result &rejected = f.read(3);
    CHECK(rejected.count == 1 && rejected.result == TR::BootloaderActive);
    CHECK(f.peer.no_request());

    // The bootloader repeats the magic number, which extends the quiet duration
    const micros_t quiet_duration = TF_RCT_POWER_CLIENT_BOOTLOADER_QUIET_DURATION;
    f.peer.pump(quiet_duration / micros_t{2});
    f.peer.respond(bootloader_magic_number);
    f.peer.pump(quiet_duration * micros_t{3} / micros_t{4});
    Result &still_rejected = f.read(4);
    CHECK(still_rejected.count == 1 && still_rejected.result == TR::BootloaderActive);

    // Requests resume after the quiet duration
    f.peer.pump(quiet_duration / micros_t{2});
    Result &resumed = f.read(5);
    EXPECT_REQUEST(f.peer, 5);
    f.peer.respond(response(5, f32(5)));
    CHECK_RESULT(f.peer, resumed, TR::Success);
    CHECK(same_bits(resumed.value, 5));
    CHECK(f.peer.no_request());

    CHECK(f.client.get_connection_status() == CS::Connected);
    CHECK(f.disconnect_reasons.empty());
}

// A valid response can contain the magic number as data. Within a response the
// magic number only counts, if the response turns out to be invalid
static void test_bootloader_within_response()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    const micros_t quiet_duration = TF_RCT_POWER_CLIENT_BOOTLOADER_QUIET_DURATION;

    // As the value of a valid response
    Result &r1 = f.read(1);
    EXPECT_REQUEST(f.peer, 1);
    f.peer.respond(response(1, bootloader_magic_number));
    CHECK_RESULT(f.peer, r1, TR::Success);
    CHECK(same_bits(r1.value, bits_to_f32(0x50F705AB)));

    // As the value of a valid response for another ID
    Result &r2 = f.read(2);
    EXPECT_REQUEST(f.peer, 2);
    f.peer.respond(response(22, bootloader_magic_number));
    f.peer.pump(50_ms);
    CHECK(r2.count == 0);
    f.peer.respond(response(2, f32(2)));
    CHECK_RESULT(f.peer, r2, TR::Success);
    CHECK(same_bits(r2.value, 2));

    // Split between the end of a valid response and the following byte
    uint32_t ending_value = 0;

    for (uint32_t prefix = 0; prefix < 0x1000000; ++prefix) {
        uint32_t candidate = (prefix << 8) | bootloader_magic_number[0];

        if (crc16(cat({{5, 8}, u32(3), u32(candidate)})) == ((bootloader_magic_number[1] << 8) | bootloader_magic_number[2])) {
            ending_value = candidate;
            break;
        }
    }

    if (CHECK(ending_value != 0)) {
        Bytes ending_response = response(3, u32(ending_value));
        CHECK(Bytes(ending_response.end() - 3, ending_response.end()) == Bytes(bootloader_magic_number.begin(), bootloader_magic_number.end() - 1));

        Result &r3 = f.read(3);
        EXPECT_REQUEST(f.peer, 3);
        f.peer.respond(cat({ending_response, {bootloader_magic_number.back()}}));
        CHECK_RESULT(f.peer, r3, TR::Success);
        CHECK(same_bits(r3.value, bits_to_f32(ending_value)));

        Result &r4 = f.read(4);
        EXPECT_REQUEST(f.peer, 4);
        f.peer.respond(response(4, f32(4)));
        CHECK_RESULT(f.peer, r4, TR::Success);
    }

    // Within an incomplete response, the bootloader repeating the magic number
    // completes the response, which then has a checksum mismatch
    Result &r5 = f.read(5);
    EXPECT_REQUEST(f.peer, 5);
    Bytes partial = response(5, f32(5));
    partial.resize(5);
    f.peer.respond(cat({partial, bootloader_magic_number}));
    f.peer.pump(50_ms);
    CHECK(r5.count == 0);
    f.peer.respond(bootloader_magic_number);
    CHECK_RESULT(f.peer, r5, TR::BootloaderActive);
    CHECK(isnan(r5.value));

    Result &rejected = f.read(6);
    CHECK(rejected.count == 1 && rejected.result == TR::BootloaderActive);
    f.peer.pump(quiet_duration + 20_ms);

    // Within an incomplete response, that is interrupted by a start byte
    Result &r7 = f.read(7);
    EXPECT_REQUEST(f.peer, 7);
    partial = response(7, f32(7));
    partial.resize(5);
    f.peer.respond(cat({partial, bootloader_magic_number, response(7, f32(7))}));
    CHECK_RESULT(f.peer, r7, TR::BootloaderActive);
    f.peer.pump(quiet_duration + 20_ms);

    // Directly after a start byte, the magic number is not a valid command
    Result &r8 = f.read(8);
    EXPECT_REQUEST(f.peer, 8);
    f.peer.respond(cat({{'+'}, bootloader_magic_number}));
    CHECK_RESULT(f.peer, r8, TR::BootloaderActive);
    f.peer.pump(quiet_duration + 20_ms);

    // Requests resume after the quiet duration
    Result &r9 = f.read(9);
    EXPECT_REQUEST(f.peer, 9);
    f.peer.respond(response(9, f32(9)));
    CHECK_RESULT(f.peer, r9, TR::Success);
    CHECK(same_bits(r9.value, 9));

    CHECK(f.client.get_connection_status() == CS::Connected);
    CHECK(f.disconnect_reasons.empty());
}

// The bootloader can interrupt a long response. Then the repeated magic number
// doesn't complete the frame before the pending transaction times out. This
// must not let the next request be sent while the bootloader is active
static void test_bootloader_within_incomplete_response()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    const micros_t quiet_duration = TF_RCT_POWER_CLIENT_BOOTLOADER_QUIET_DURATION;

    Result &pending = f.read(1, 100_ms);
    EXPECT_REQUEST(f.peer, 1);
    Result &scheduled = f.read(2);

    // Start byte, command, 2 length bytes and ID of a long response that
    // announces 304 bytes. None of these bytes is escaped
    Bytes partial = frame(6, cat({u32(1), Bytes(300, 'y')}));
    partial.resize(1 + 3 + 4);
    CHECK(partial == cat({{'+', 0x06, 0x01, 0x30}, u32(1)}));

    f.peer.respond(cat({partial, bootloader_magic_number}));
    CHECK_RESULT(f.peer, pending, TR::BootloaderActive);
    CHECK_RESULT(f.peer, scheduled, TR::BootloaderActive);
    CHECK(isnan(pending.value) && isnan(scheduled.value));
    CHECK(f.peer.no_request());

    // The bootloader repeats the magic number, which extends the quiet duration
    Result &rejected = f.read(3);
    CHECK(rejected.count == 1 && rejected.result == TR::BootloaderActive);
    f.peer.respond(bootloader_magic_number);
    f.peer.pump(quiet_duration * micros_t{3} / micros_t{4});
    Result &still_rejected = f.read(4);
    CHECK(still_rejected.count == 1 && still_rejected.result == TR::BootloaderActive);
    CHECK(f.peer.rx.empty());

    // Requests resume after the quiet duration, the interrupted frame doesn't
    // affect the next response
    f.peer.pump(quiet_duration / micros_t{2});
    Result &resumed = f.read(5);
    EXPECT_REQUEST(f.peer, 5);
    f.peer.respond(response(5, f32(5)));
    CHECK_RESULT(f.peer, resumed, TR::Success);
    CHECK(same_bits(resumed.value, 5));

    CHECK(f.client.get_connection_status() == CS::Connected);
    CHECK(f.disconnect_reasons.empty());
}

static void test_bootloader_reconnect()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    f.peer.respond(bootloader_magic_number);
    f.peer.pump(20_ms);
    CHECK(f.read(1).result == TR::BootloaderActive);

    // A new connection starts without the bootloader state
    f.client.disconnect();
    f.peer.close_peer();
    f.connect_results.clear();

    if (!CHECK(f.connect())) {
        return;
    }

    Result &r2 = f.read(2);
    EXPECT_REQUEST(f.peer, 2);
    f.peer.respond(response(2, f32(2)));
    CHECK_RESULT(f.peer, r2, TR::Success);
}

static void test_timeout()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    Result &r1 = f.read(1, 50_ms);
    EXPECT_REQUEST(f.peer, 1);
    CHECK_RESULT(f.peer, r1, TR::Timeout);
    CHECK(isnan(r1.value));

    // A late response to the timed out transaction is ignored
    Result &r2 = f.read(2);
    EXPECT_REQUEST(f.peer, 2);
    f.peer.respond(response(1, f32(1)));
    f.peer.pump(20_ms);
    CHECK(r2.count == 0);
    f.peer.respond(response(2, f32(2)));
    CHECK_RESULT(f.peer, r2, TR::Success);
    CHECK(same_bits(r2.value, 2));
    CHECK(r1.count == 1);
}

static void test_arguments_and_queue_limit()
{
    Fixture f;

    Result &not_connected = f.read(1);
    CHECK(not_connected.count == 1 && not_connected.result == TR::NotConnected);

    if (!CHECK(f.connect())) {
        return;
    }

    Result &negative_timeout = f.read(1, -1_s);
    CHECK(negative_timeout.count == 1 && negative_timeout.result == TR::InvalidArgument);

    f.results.clear();

    for (size_t i = 0; i < TF_RCT_POWER_CLIENT_MAX_SCHEDULED_TRANSACTION_COUNT; ++i) {
        CHECK(f.read(static_cast<uint32_t>(i)).count == 0);
    }

    Result &rejected = f.read(99);
    CHECK(rejected.count == 1 && rejected.result == TR::NoTransactionAvailable);

    // The pending transaction doesn't count against the limit
    f.client.tick();
    CHECK(f.read(100).count == 0);

    f.client.disconnect();

    CHECK(f.count_results(TR::Aborted) == TF_RCT_POWER_CLIENT_MAX_SCHEDULED_TRANSACTION_COUNT + 1);
    CHECK(f.disconnect_reasons == std::vector<DR>{DR::Requested});
}

static void test_peer_disconnect()
{
    Fixture f;

    if (!CHECK(f.connect())) {
        return;
    }

    Result &pending = f.read(1);
    EXPECT_REQUEST(f.peer, 1);
    Result &scheduled = f.read(2);

    f.peer.close_peer();

    CHECK_RESULT(f.peer, pending, TR::Aborted);
    CHECK_RESULT(f.peer, scheduled, TR::Aborted);
    CHECK(f.disconnect_reasons == std::vector<DR>{DR::DisconnectedByPeer});
    CHECK(f.client.get_connection_status() == CS::Disconnected);
}

struct PoolShare
{
    TFRCTPowerSharedClient *rct() const { return static_cast<TFRCTPowerSharedClient *>(client); }

    TFGenericTCPSharedClient *client = nullptr;
    std::vector<CR> connect_results;
    std::vector<Level> connect_levels;
    std::vector<DR> disconnect_reasons;
};

static void test_pool()
{
    TFRCTPowerClientPool pool;
    Peer peer([&pool]() { pool.tick(); });
    PoolShare shares[2];

    for (PoolShare &share : shares) {
        pool.acquire("127.0.0.1", port, &share.client,
        [&share](CR result, int, TFGenericTCPSharedClient *client, Level level) {
            share.client = client;
            share.connect_results.push_back(result);
            share.connect_levels.push_back(level);
        },
        [&share](DR reason, int, TFGenericTCPSharedClient *, Level) {
            share.client = nullptr;
            share.disconnect_reasons.push_back(reason);
        });
    }

    if (CHECK(peer.wait([&]() { return !shares[1].connect_results.empty() && peer.fd >= 0; }))) {
        CHECK(shares[0].connect_results == std::vector<CR>{CR::Connected});
        CHECK(shares[0].connect_levels == std::vector<Level>{Level::Primary});
        CHECK(shares[1].connect_results == std::vector<CR>{CR::Connected});
        CHECK(shares[1].connect_levels == std::vector<Level>{Level::Secondary});

        // Both shares read over the one connection
        for (uint32_t i = 0; i < 2; ++i) {
            Result result;

            shares[i].rct()->read_float(10 + i, 1_s, [&result](TR transaction_result, float value) {
                ++result.count;
                result.result = transaction_result;
                result.value  = value;
            });

            EXPECT_REQUEST(peer, 10 + i);
            peer.respond(response(10 + i, f32(static_cast<float>(i))));
            CHECK_RESULT(peer, result, TR::Success);
            CHECK(same_bits(result.value, static_cast<float>(i)));
        }

        peer.pump(20_ms);
        CHECK(peer.accept_count == 1);

        // Releasing one share keeps the connection for the other
        pool.release(shares[0].client);
        peer.pump(20_ms);
        CHECK(!peer.closed);
        CHECK(shares[1].disconnect_reasons.empty());

        // Releasing the last share closes the connection
        pool.release(shares[1].client);
        CHECK(peer.wait([&]() { return peer.closed; }));
        CHECK(shares[0].disconnect_reasons == std::vector<DR>{DR::Requested});
        CHECK(shares[1].disconnect_reasons == std::vector<DR>{DR::Requested});
    }

    for (PoolShare &share : shares) {
        if (share.client != nullptr) {
            pool.release(share.client);
        }
    }

    // The pool doesn't free its slots on destruction
    pool.tick();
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

    struct sockaddr_in addr;
    socklen_t addr_len = sizeof(addr);
    memset(&addr, 0, sizeof(addr));

    addr.sin_family      = AF_INET;
    addr.sin_port        = 0;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    listen_fd = socket(AF_INET, SOCK_STREAM, 0);

    if (listen_fd < 0
     || bind(listen_fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) < 0
     || getsockname(listen_fd, reinterpret_cast<struct sockaddr *>(&addr), &addr_len) < 0
     || listen(listen_fd, 5) < 0
     || fcntl(listen_fd, F_SETFL, fcntl(listen_fd, F_GETFL, 0) | O_NONBLOCK) < 0) {
        printf("could not listen on loopback: %s\n", strerror(errno));
        return 1;
    }

    port = ntohs(addr.sin_port);

    RUN(test_crc);
    RUN(test_read);
    RUN(test_serialization);
    RUN(test_escaping);
    RUN(test_framing);
    RUN(test_checksum_mismatch);
    RUN(test_spec_examples);
    RUN(test_length_mismatch);
    RUN(test_length_limits);
    RUN(test_bootloader);
    RUN(test_bootloader_within_response);
    RUN(test_bootloader_within_incomplete_response);
    RUN(test_bootloader_reconnect);
    RUN(test_timeout);
    RUN(test_arguments_and_queue_limit);
    RUN(test_peer_disconnect);
    RUN(test_pool);

    close(listen_fd);

    printf("%d of %d checks failed\n", failure_count, check_count);

    return failure_count == 0 ? 0 : 1;
}
