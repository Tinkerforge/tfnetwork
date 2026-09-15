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

#include <signal.h>

#include "../src/TFNetwork.h"
#include "../src/TFModbusTCPServer.h"

static volatile bool running = true;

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

    uint16_t holding_register_values[UINT16_MAX] = {};

    TFNetwork::logfln("start...");
    bool started = server.start(&bind_address, 502,
    [](const ip_addr_t *peer_address, uint16_t port) {
        char address_str[TF_NETWORK_IP_ADDR_NTOA_BUFFER_LENGTH];
        TFNetwork::ip_addr_ntoa(address_str, sizeof(address_str), const_cast<ip_addr_t *>(peer_address));
        TFNetwork::logfln("client connected: peer_address=%s port=%u", address_str, port);
    },
    [](const ip_addr_t *peer_address, uint16_t port, TFModbusTCPServerDisconnectReason reason, int error_number) {
        char address_str[TF_NETWORK_IP_ADDR_NTOA_BUFFER_LENGTH];
        TFNetwork::ip_addr_ntoa(address_str, sizeof(address_str), const_cast<ip_addr_t *>(peer_address));
        TFNetwork::logfln("client disconnected: peer_address=%s port=%u reason=%s error_number=%d",
                          address_str, port,
                          get_tf_modbus_tcp_server_client_disconnect_reason_name(reason),
                          error_number);
    },
    [&holding_register_values](uint8_t unit_id, TFModbusTCPFunctionCode function_code, uint16_t start_address, uint16_t data_count, void *data_values) {
        if (unit_id == 3) {
            return TFModbusTCPExceptionCode::ForceTimeout;
        }

        if (function_code == TFModbusTCPFunctionCode::ReadCoils) {
            TFNetwork::logfln("read_coils unit_id=%u start_address=%u data_count=%u data_values=...", unit_id, start_address, data_count);

            for (uint16_t i = 0; i < data_count; ++i) {
                if (((start_address + i) & 1) == 0) {
                    static_cast<uint8_t *>(data_values)[i / 8] &= ~static_cast<uint8_t>(1 << (i % 8));
                }
                else {
                    static_cast<uint8_t *>(data_values)[i / 8] |= static_cast<uint8_t>(1 << (i % 8));
                }

                TFNetwork::logfln("  %u: %u", i, (static_cast<uint8_t *>(data_values)[i / 8] >> (i % 8)) & 1);
            }

            return TFModbusTCPExceptionCode::Success;
        }
        else if (function_code == TFModbusTCPFunctionCode::ReadDiscreteInputs) {
            TFNetwork::logfln("read_discrete_inputs unit_id=%u start_address=%u data_count=%u data_values=...", unit_id, start_address, data_count);

            for (uint16_t i = 0; i < data_count; ++i) {
                if (((start_address + i) & 1) == 0) {
                    static_cast<uint8_t *>(data_values)[i / 8] &= ~static_cast<uint8_t>(1 << (i % 8));
                }
                else {
                    static_cast<uint8_t *>(data_values)[i / 8] |= static_cast<uint8_t>(1 << (i % 8));
                }

                TFNetwork::logfln("  %u: %u", i, (static_cast<uint8_t *>(data_values)[i / 8] >> (i % 8)) & 1);
            }

            return TFModbusTCPExceptionCode::Success;
        }
        else if (function_code == TFModbusTCPFunctionCode::ReadHoldingRegisters) {
            TFNetwork::logfln("read_holding_registers unit_id=%u start_address=%u data_count=%u data_values=...", unit_id, start_address, data_count);

            for (uint16_t i = 0; i < data_count; ++i) {
                static_cast<uint16_t *>(data_values)[i] = holding_register_values[start_address + i];

                TFNetwork::logfln("  %u: %u", i, static_cast<uint16_t *>(data_values)[i]);
            }

            if (start_address == 5 && data_count == 1) {
                static_cast<uint16_t *>(data_values)[0] = 1;
            }

            /*if (start_address == 1034 && data_count == 2) {
                static_cast<uint16_t *>(data_values)[0] = 0;
                static_cast<uint16_t *>(data_values)[1] = 0;
            }*/

            return TFModbusTCPExceptionCode::Success;
        }
        else if (function_code == TFModbusTCPFunctionCode::ReadInputRegisters) {
            TFNetwork::logfln("read_input_registers unit_id=%u start_address=%u data_count=%u data_values=...", unit_id, start_address, data_count);

            for (uint16_t i = 0; i < data_count; ++i) {
                static_cast<uint16_t *>(data_values)[i] = start_address + i;

                TFNetwork::logfln("  %u: %u", i, static_cast<uint16_t *>(data_values)[i]);
            }

            return TFModbusTCPExceptionCode::Success;
        }
        else if (function_code == TFModbusTCPFunctionCode::WriteMultipleCoils) {
            TFNetwork::logfln("write_multiple_coils unit_id=%u start_address=%u data_count=%u data_values=...", unit_id, start_address, data_count);

            for (uint16_t i = 0; i < data_count; ++i) {
                TFNetwork::logfln("  %u: %u", i, (static_cast<uint8_t *>(data_values)[i / 8] >> (i % 8)) & 1);
            }

            return TFModbusTCPExceptionCode::Success;
        }
        else if (function_code == TFModbusTCPFunctionCode::WriteMultipleRegisters) {
            TFNetwork::logfln("write_multiple_registers unit_id=%u start_address=%u data_count=%u data_values=...", unit_id, start_address, data_count);

            for (uint16_t i = 0; i < data_count; ++i) {
                holding_register_values[start_address + i] = static_cast<uint16_t *>(data_values)[i];

                TFNetwork::logfln("  %u: %u", i, static_cast<uint16_t *>(data_values)[i]);
            }

            return TFModbusTCPExceptionCode::Success;
        }
        else if (function_code == TFModbusTCPFunctionCode::MaskWriteRegister) {
            TFNetwork::logfln("mask_write_register unit_id=%u start_address=%u and_mask=%u or_mask=%u", unit_id, start_address,
                              static_cast<uint16_t *>(data_values)[0], static_cast<uint16_t *>(data_values)[1]);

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
