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

#include <sys/time.h>
#include <sys/random.h>
#include <TFTools/Micros.h>

#include "../src/TFNetwork.h"

micros_t now_us()
{
    struct timeval tv;
    static int64_t baseline_sec = 0;

    gettimeofday(&tv, nullptr);

    if (baseline_sec == 0) {
        baseline_sec = tv.tv_sec;
    }

    return micros_t{(static_cast<int64_t>(tv.tv_sec) - baseline_sec) * 1000000 + tv.tv_usec};
}

// Allows tests to suppress the debug log while transferring large amounts of data
bool tf_network_test_log_muted = false;

void TFNetwork::vlogfln(const char *format, va_list args)
{
    if (tf_network_test_log_muted) {
        return;
    }

    printf("%li | ", now_us().as<int64_t>());
    vprintf(format, args);
    puts("");
}

uint16_t TFNetwork::get_random_uint16()
{
    uint16_t r;

    if (getrandom(&r, sizeof(r), 0) != sizeof(r)) {
        ::abort();
    }

    return r;
}

void TFNetwork::abort(const char *message)
{
    printf("%s\n", message);
    ::abort();
}
