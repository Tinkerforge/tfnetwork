/* TFNetwork
 * Copyright (C) 2025 Matthias Bolte <matthias@tinkerforge.com>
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

uint32_t f32_to_u32(float value)
{
    union {
        float f32;
        uint32_t u32;
    } u;

    u.f32 = value;

    return u.u32;
}

int main()
{
    signal(SIGINT, sigint_handler);

    TFModbusTCPServer server(TFModbusTCPByteOrder::Host);

    ip_addr_t bind_address;
    ip_addr_set_any(bind_address);

#define R(a, b) (((a) << 8) | (b))
#define F32(v) (uint16_t)(f32_to_u32(v) >> 16), (uint16_t)(f32_to_u32(v) & 0xFFFF)

    uint16_t base_address = 40000;

    uint16_t register_values[] = {
        0x5375, 0x6E53, // Sun Spec ID

        // Common Model header
        1, // ID
        65, // L

        // Common Model block
        R('T', 'i'), R('n', 'k'), R('e', 'r'), R('f', 'o'), R('r', 'g'), R('e', ' '), R('G', 'm'), R('b', 'H'), 0, 0, 0, 0, 0, 0, 0, 0, // Mn
        R('S', 'i'), R('m', 'u'), R('l', 'a'), R('t', 'o'), R('r', ' '), R('1', '\0'), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // Md
        0, 0, 0, 0, 0, 0, 0, 0, // Opt
        R('1', '.'), R('0', '.'), R('0', '\0'), 0, 0, 0, 0, 0, // Vr
        R('X', '1'), R('Y', '2'), R('Z', '3'), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // SN
        1, // DA

        // Model 714 header
        714, // ID
        18 + 25 * 2, // L

        // Model 714 block
        UINT16_MAX, UINT16_MAX, // PrtAlrms
        2, // NPrt
        (uint16_t)INT16_MIN, // DCA
        (uint16_t)INT16_MIN, // DCW
        UINT16_MAX, UINT16_MAX, UINT16_MAX, UINT16_MAX, // DCWhInj
        UINT16_MAX, UINT16_MAX, UINT16_MAX, UINT16_MAX, // DCWhAbs
        0, // DCA_SF
        0, // DCV_SF
        0, // DCW_SF
        (uint16_t)INT16_MIN, // DCWH_SF
        0, // Tmp_SF
        0, // PrtTyp
        1, // ID
        R('F', 'a'), R('k', 'e'), R('-', '1'), 0, 0, 0, 0, 0, // IDStr
        123, // DCA
        45, // DCV
        123 * 45, // DCW
        UINT16_MAX, UINT16_MAX, UINT16_MAX, UINT16_MAX, // DCWhInj
        UINT16_MAX, UINT16_MAX, UINT16_MAX, UINT16_MAX, // DCWhAbs
        99, // Tmp
        1, // DCSta
        UINT16_MAX, UINT16_MAX, // DCAlrm
        0, // PrtTyp
        2, // ID
        R('F', 'a'), R('k', 'e'), R('-', '2'), 0, 0, 0, 0, 0, // IDStr
        4, // DCA
        321, // DCV
        4 * 321, // DCW
        UINT16_MAX, UINT16_MAX, UINT16_MAX, UINT16_MAX, // DCWhInj
        UINT16_MAX, UINT16_MAX, UINT16_MAX, UINT16_MAX, // DCWhAbs
        (uint16_t)-99, // Tmp
        1, // DCSta
        UINT16_MAX, UINT16_MAX, // DCAlrm

        // Model 802 header
        802, // ID
        62, // L

        // Model 802 block
        UINT16_MAX, // AHRtg
        UINT16_MAX, // WHRtg
        UINT16_MAX, // WChaRteMax
        UINT16_MAX, // WDisChaRteMax
        UINT16_MAX, // DisChaRte
        UINT16_MAX, // SoCMax
        UINT16_MAX, // SoCMin
        UINT16_MAX, // SocRsvMax
        UINT16_MAX, // SoCRsvMin
        42, // SoC
        UINT16_MAX, // DoD
        UINT16_MAX, // SoH
        UINT16_MAX, UINT16_MAX, // NCyc
        UINT16_MAX, // ChaSt
        UINT16_MAX, // LocRemCtl
        UINT16_MAX, // Hb
        UINT16_MAX, // CtrlHb
        UINT16_MAX, // AlmRst
        UINT16_MAX, // Typ
        UINT16_MAX, // State
        UINT16_MAX, // StateVnd
        UINT16_MAX, UINT16_MAX, // WarrDt
        UINT16_MAX, UINT16_MAX, // Evt1
        UINT16_MAX, UINT16_MAX, // Evt2
        UINT16_MAX, UINT16_MAX, // EvtVnd1
        UINT16_MAX, UINT16_MAX, // EvtVnd2
        100, // V
        UINT16_MAX, // VMax
        UINT16_MAX, // VMin
        UINT16_MAX, // CellVMax
        UINT16_MAX, // CellVMaxStr
        UINT16_MAX, // CellVMaxMod
        UINT16_MAX, // CellVMin
        UINT16_MAX, // CellVMinStr
        UINT16_MAX, // CellVMinMod
        UINT16_MAX, // CellVAvg
        5, // A
        UINT16_MAX, // AChaMax
        UINT16_MAX, // ADisChaMax
        500, // W
        UINT16_MAX, // ReqInvState
        (uint16_t)INT16_MIN, // ReqW
        UINT16_MAX, // SetOp
        UINT16_MAX, // SetInvState
        0, // AHRtg_SF
        0, // WHRtg_SF
        0, // WChaDisChaMax_SF
        (uint16_t)INT16_MIN, // DisChaRte_SF
        0, // SoC_SF
        (uint16_t)INT16_MIN, // DoD_SF
        (uint16_t)INT16_MIN, // SoH_SF
        0, // V_SF
        0, // CellV_SF
        0, // A_SF
        0, // AMax_SF
        0, // W_SF

        // Common Model header
        1, // ID
        65, // L

        // Common Model block
        R('T', 'i'), R('n', 'k'), R('e', 'r'), R('f', 'o'), R('r', 'g'), R('e', ' '), R('G', 'm'), R('b', 'H'), 0, 0, 0, 0, 0, 0, 0, 0, // Mn
        R('S', 'i'), R('m', 'u'), R('l', 'a'), R('t', 'o'), R('r', ' '), R('2', '\0'), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // Md
        0, 0, 0, 0, 0, 0, 0, 0, // Opt
        R('1', '.'), R('0', '.'), R('0', '\0'), 0, 0, 0, 0, 0, // Vr
        R('A', '1'), R('B', '2'), R('C', '3'), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // SN
        1, // DA

        // Model 113 header
        113, // ID
        60, // L

        // Model 113 block
        F32(4321), // A
        F32(11), // AphA
        F32(12), // AphB
        F32(13), // AphC
        F32(401), // PPVphAB
        F32(402), // PPVphBC
        F32(403), // PPVphCA
        F32(231), // PhVphA
        F32(232), // PhVphB
        F32(233), // PhVphC
        F32(10000), // W
        F32(50.05), // Hz
        F32(1), // VA
        F32(2), // VAr
        F32(85), // PF
        F32(987654), // WH
        F32(100), // DCA
        F32(1000), // DCV
        F32(100000), // DCW
        F32(21.43), // TmpCap
        F32(22.44), // TmpSnk
        F32(23.45), // TmpTrns
        F32(24.46), // TmpOt
        4, // St
        UINT16_MAX, // StVnd
        UINT16_MAX, UINT16_MAX, // Evt1
        UINT16_MAX, UINT16_MAX, // Evt2
        UINT16_MAX, UINT16_MAX, // EvtVnd1
        UINT16_MAX, UINT16_MAX, // EvtVnd2
        UINT16_MAX, UINT16_MAX, // EvtVnd3
        UINT16_MAX, UINT16_MAX, // EvtVnd4

        // Model 124 header
        124, // ID
        24, // L

        0, // WChaMax
        0, // WChaGra
        0, // WDisChaGra
        0, // StorCtl_Mod
        0, // VAChaMax
        0, // MinRsvPct
        0, // ChaState
        0, // StorAval
        0, // InBatV
        0, // ChaSt
        0, // OutWRte
        0, // InWRte
        0, // InOutWRte_WinTms
        0, // InOutWRte_RvrtTms
        0, // InOutWRte_RmpTms
        0, // ChaGriSet
        0, // WChaMax_SF
        0, // WChaDisChaGra_SF
        0, // VAChaMax_SF
        0, // MinRsvPct_SF
        0, // ChaState_SF
        0, // StorAval_SF
        0, // InBatV_SF
        (uint16_t)-2, // InOutWRte_SF

        // End Model header
        UINT16_MAX,
        0
    };

    uint16_t register_count = sizeof(register_values) / sizeof(register_values[0]);

    TFNetwork::logfln("start...");
    bool started = server.start(&bind_address, 502,
    [](uint64_t connection_id, const ip_addr_t *peer_address, uint16_t port) {
        char address_str[TF_NETWORK_IP_ADDR_NTOA_BUFFER_LENGTH];
        TFNetwork::ip_addr_ntoa(address_str, sizeof(address_str), const_cast<ip_addr_t *>(peer_address));
        TFNetwork::logfln("connected connection_id=%" PRIu64 " peer_address=%s port=%u", connection_id, address_str, port);
    },
    [](uint64_t connection_id, const ip_addr_t *peer_address, uint16_t port, TFModbusTCPServerDisconnectReason reason, int error_number) {
        char address_str[TF_NETWORK_IP_ADDR_NTOA_BUFFER_LENGTH];
        TFNetwork::ip_addr_ntoa(address_str, sizeof(address_str), const_cast<ip_addr_t *>(peer_address));
        TFNetwork::logfln("disconnected connection_id=%" PRIu64 " peer_address=%s port=%u reason=%s error_number=%d",
                          connection_id, address_str, port,
                          get_tf_modbus_tcp_server_client_disconnect_reason_name(reason),
                          error_number);
    },
    [base_address, &register_values, register_count](uint64_t connection_id, uint8_t unit_id, TFModbusTCPFunctionCode function_code, uint16_t start_address, uint16_t data_count, void *data_values) {
        if (unit_id != 1) {
            return TFModbusTCPExceptionCode::GatewayPathUnavailable;
        }

        if (function_code == TFModbusTCPFunctionCode::ReadHoldingRegisters) {
            TFNetwork::logfln("read_holding_registers connection_id=%" PRIu64 " unit_id=%u start_address=%u|0x%X data_count=%u data_values=...",
                              connection_id, unit_id, start_address, start_address, data_count);

            if (start_address < base_address) {
                TFNetwork::logfln("  IllegalDataAddress");

                return TFModbusTCPExceptionCode::IllegalDataAddress;
            }

            uint16_t address_offset = start_address - base_address;

            if (address_offset + data_count > register_count) {
                TFNetwork::logfln("  IllegalDataAddress");

                return TFModbusTCPExceptionCode::IllegalDataAddress;
            }

            for (uint16_t i = 0; i < data_count; ++i) {
                set_register(data_values, i, register_values[address_offset + i]);

                TFNetwork::logfln("  %u|0x%X [%u]: %u", start_address + i, start_address + i, i, get_register(data_values, i));
            }
        }
        else if (function_code == TFModbusTCPFunctionCode::WriteMultipleRegisters) {
            TFNetwork::logfln("write_multiple_registers connection_id=%" PRIu64 " unit_id=%u start_address=%u|0x%X data_count=%u data_values=...",
                              connection_id, unit_id, start_address, start_address, data_count);

            if (start_address < base_address) {
                TFNetwork::logfln("  IllegalDataAddress");

                return TFModbusTCPExceptionCode::IllegalDataAddress;
            }

            uint16_t address_offset = start_address - base_address;

            if (address_offset + data_count > register_count) {
                TFNetwork::logfln("  IllegalDataAddress");

                return TFModbusTCPExceptionCode::IllegalDataAddress;
            }

            for (uint16_t i = 0; i < data_count; ++i) {
                register_values[address_offset + i] = get_register(data_values, i);

                TFNetwork::logfln("  %u|0x%X [%u]: %u", start_address + i, start_address + i, i, get_register(data_values, i));
            }
        }
        else {
            return TFModbusTCPExceptionCode::IllegalFunction;
        }

        return TFModbusTCPExceptionCode::Success;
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
