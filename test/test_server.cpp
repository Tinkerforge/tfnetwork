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

#include <inttypes.h>
#include <signal.h>
#include <string.h>
#include <array>

#include "../src/TFNetwork.h"
#include "../src/TFModbusTCPServer.h"

static volatile bool running = true;

// data_values is not necessarily 2-byte aligned
static uint16_t get_register(const void *data_values, size_t index)
{
    uint16_t value;

    memcpy(&value, static_cast<const uint8_t *>(data_values) + index * 2, sizeof(value));

    return value;
}

static void set_register(void *data_values, size_t index, uint16_t value)
{
    memcpy(static_cast<uint8_t *>(data_values) + index * 2, &value, sizeof(value));
}

void sigint_handler(int dummy)
{
    (void)dummy;

    TFNetwork::logfln("received SIGINT");

    running = false;
}

int main()
{
    signal(SIGINT, sigint_handler);

    TFModbusTCPServer server(TFModbusTCPByteOrder::Host);

    ip_addr_t bind_address;
    ip_addr_set_any(bind_address);

    uint16_t holding_register_values[UINT16_MAX + 1] = {};

    for (size_t i = 0; i < std::size(holding_register_values); ++i) {
        holding_register_values[i] = i;
    }

    uint8_t coil_values[UINT16_MAX + 1] = {};

    for (size_t i = 0; i < std::size(coil_values); ++i) {
        coil_values[i] = i & 1;
    }

    TFNetwork::logfln("start...");
    bool started = server.start(&bind_address, 502,
    [](uint64_t connection_id, const ip_addr_t *peer_address, uint16_t port) {
        char address_str[TF_NETWORK_IP_ADDR_NTOA_BUFFER_LENGTH];
        TFNetwork::ip_addr_ntoa(address_str, sizeof(address_str), const_cast<ip_addr_t *>(peer_address));
        TFNetwork::logfln("client connected: connection_id=%" PRIu64 " peer_address=%s port=%u", connection_id, address_str, port);
    },
    [](uint64_t connection_id, const ip_addr_t *peer_address, uint16_t port, TFModbusTCPServerDisconnectReason reason, int error_number) {
        char address_str[TF_NETWORK_IP_ADDR_NTOA_BUFFER_LENGTH];
        TFNetwork::ip_addr_ntoa(address_str, sizeof(address_str), const_cast<ip_addr_t *>(peer_address));
        TFNetwork::logfln("client disconnected: connection_id=%" PRIu64 " peer_address=%s port=%u reason=%s error_number=%d",
                          connection_id, address_str, port,
                          get_tf_modbus_tcp_server_client_disconnect_reason_name(reason),
                          error_number);
    },
    [&holding_register_values, &coil_values](uint64_t connection_id, uint8_t unit_id, TFModbusTCPFunctionCode function_code, uint16_t start_address, uint16_t data_count, void *data_values) {
        if (unit_id == 3) {
            return TFModbusTCPExceptionCode::ForceTimeout;
        }

        if (function_code == TFModbusTCPFunctionCode::ReadCoils) {
            TFNetwork::logfln("read_coils connection_id=%" PRIu64 " unit_id=%u start_address=%u|0x%X data_count=%u data_values=...",
                              connection_id, unit_id, start_address, start_address, data_count);

            for (uint16_t i = 0; i < data_count; ++i) {
                if (coil_values[start_address + i] == 0) {
                    static_cast<uint8_t *>(data_values)[i / 8] &= ~static_cast<uint8_t>(1 << (i % 8));
                }
                else {
                    static_cast<uint8_t *>(data_values)[i / 8] |= static_cast<uint8_t>(1 << (i % 8));
                }

                TFNetwork::logfln("  %u|0x%X [%u]: %u", start_address + i, start_address + i, i, (static_cast<uint8_t *>(data_values)[i / 8] >> (i % 8)) & 1);
            }

            return TFModbusTCPExceptionCode::Success;
        }
        else if (function_code == TFModbusTCPFunctionCode::ReadDiscreteInputs) {
            TFNetwork::logfln("read_discrete_inputs connection_id=%" PRIu64 " unit_id=%u start_address=%u|0x%X data_count=%u data_values=...",
                              connection_id, unit_id, start_address, start_address, data_count);

            for (uint16_t i = 0; i < data_count; ++i) {
                if (((start_address + i) & 1) == 0) {
                    static_cast<uint8_t *>(data_values)[i / 8] &= ~static_cast<uint8_t>(1 << (i % 8));
                }
                else {
                    static_cast<uint8_t *>(data_values)[i / 8] |= static_cast<uint8_t>(1 << (i % 8));
                }

                TFNetwork::logfln("  %u|0x%X [%u]: %u", start_address + i, start_address + i, i, (static_cast<uint8_t *>(data_values)[i / 8] >> (i % 8)) & 1);
            }

            return TFModbusTCPExceptionCode::Success;
        }
        else if (function_code == TFModbusTCPFunctionCode::ReadHoldingRegisters) {
            TFNetwork::logfln("read_holding_registers connection_id=%" PRIu64 " unit_id=%u start_address=%u|0x%X data_count=%u data_values=...",
                              connection_id, unit_id, start_address, start_address, data_count);

            for (uint16_t i = 0; i < data_count; ++i) {
                set_register(data_values, i, holding_register_values[start_address + i]);

                TFNetwork::logfln("  %u|0x%X [%u]: %u", start_address + i, start_address + i, i, get_register(data_values, i));
            }

            if (start_address == 5 && data_count == 1) {
                set_register(data_values, 0, 1);
            }

            /*if (start_address == 1034 && data_count == 2) {
                set_register(data_values, 0, 0);
                set_register(data_values, 1, 0);
            }*/

            return TFModbusTCPExceptionCode::Success;
        }
        else if (function_code == TFModbusTCPFunctionCode::ReadInputRegisters) {
            TFNetwork::logfln("read_input_registers connection_id=%" PRIu64 " unit_id=%u start_address=%u|0x%X data_count=%u data_values=...",
                              connection_id, unit_id, start_address, start_address, data_count);

            for (uint16_t i = 0; i < data_count; ++i) {
                set_register(data_values, i, start_address + i);

                TFNetwork::logfln("  %u|0x%X [%u]: %u", start_address + i, start_address + i, i, get_register(data_values, i));
            }

            return TFModbusTCPExceptionCode::Success;
        }
        else if (function_code == TFModbusTCPFunctionCode::WriteMultipleCoils) {
            TFNetwork::logfln("write_multiple_coils connection_id=%" PRIu64 " unit_id=%u start_address=%u|0x%X data_count=%u data_values=...",
                              connection_id, unit_id, start_address, start_address, data_count);

            for (uint16_t i = 0; i < data_count; ++i) {
                coil_values[start_address + i] = (static_cast<uint8_t *>(data_values)[i / 8] >> (i % 8)) & 1;

                TFNetwork::logfln("  %u|0x%X [%u]: %u", start_address + i, start_address + i, i, coil_values[start_address + i]);
            }

            return TFModbusTCPExceptionCode::Success;
        }
        else if (function_code == TFModbusTCPFunctionCode::WriteMultipleRegisters) {
            TFNetwork::logfln("write_multiple_registers connection_id=%" PRIu64 " unit_id=%u start_address=%u|0x%X data_count=%u data_values=...",
                              connection_id, unit_id, start_address, start_address, data_count);

            for (uint16_t i = 0; i < data_count; ++i) {
                holding_register_values[start_address + i] = get_register(data_values, i);

                TFNetwork::logfln("  %u|0x%X [%u]: %u", start_address + i, start_address + i, i, get_register(data_values, i));
            }

            return TFModbusTCPExceptionCode::Success;
        }
        else if (function_code == TFModbusTCPFunctionCode::MaskWriteRegister) {
            uint16_t and_mask  = get_register(data_values, 0);
            uint16_t or_mask   = get_register(data_values, 1);
            uint16_t old_value = holding_register_values[start_address];
            uint16_t new_value = (old_value & and_mask) | (or_mask & ~and_mask);

            TFNetwork::logfln("mask_write_register connection_id=%" PRIu64 " unit_id=%u start_address=%u|0x%X and_mask=%u or_mask=%u",
                              connection_id, unit_id, start_address, start_address, and_mask, or_mask);

            holding_register_values[start_address] = new_value;

            TFNetwork::logfln("  %u|0x%X: %u -> %u", start_address, start_address, old_value, new_value);

            return TFModbusTCPExceptionCode::Success;
        }

        return TFModbusTCPExceptionCode::ForceTimeout;
    });

    if (started) {
        while (running) {
            server.tick();
            usleep(100);
        }

        TFNetwork::logfln("stop...");
        server.stop();
        server.tick();
    }

    return 0;
}
