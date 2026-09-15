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

#pragma once

#include <functional>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <lwip/ip_addr.h>

// TF_NETWORK_DEBUG_LOG 0 or undefined = debug logging is off
// TF_NETWORK_DEBUG_LOG 1 = debug logging is on
// TF_NETWORK_DEBUG_LOG 2 = debug logging is on and includes all sent and received data

#if defined(TF_NETWORK_DEBUG_LOG) && TF_NETWORK_DEBUG_LOG > 0
#define tf_network_debugfln(fmt, ...) TFNetwork::logfln("%s[%p]::%s" fmt, class_name, static_cast<void *>(this), __func__ __VA_OPT__(,) __VA_ARGS__)
#else
#define tf_network_debugfln(fmt, ...) do {} while (0)
#endif

#define TF_NETWORK_IP_ADDR_NTOA_BUFFER_LENGTH INET6_ADDRSTRLEN

#define TF_NETWORK_NON_REENTRANT \
    if (non_reentrant != nullptr) { \
        TFNetwork::abortf<128>("%s: A call to %s() illegally reentered %s()", class_name, non_reentrant, __func__); \
    } \
    TFNetwork::NonReentrantScope scope(__func__, &non_reentrant);

typedef std::function<void(ip_addr_t *address, int error_number)> TFNetworkResolveResultCallback;

namespace TFNetwork
{
    const char *printf_safe(const char *string);

    void vlogfln(const char *fmt, va_list args);

    [[gnu::format(__printf__, 1, 2)]]
    void logfln(const char *fmt, ...);

    void resolve(const char *host, TFNetworkResolveResultCallback &&callback);

    uint16_t get_random_uint16();

    [[gnu::noreturn]]
    void abort(const char *message);

    template<size_t buf_len>
    [[gnu::noinline]]
    [[gnu::noreturn]]
    [[gnu::format(__printf__, 1, 2)]]
    void abortf(const char *fmt, ...)
    {
        char buf[buf_len]; // buffer must be on the stack to be included in a coredump
        va_list args;

        va_start(args, fmt);
        vsnprintf(buf, buf_len, fmt, args);
        va_end(args);

        abort(buf);
    }

    class NonReentrantScope final
    {
    public:
        NonReentrantScope(const char *function, const char **non_reentrant_ptr_) : non_reentrant_ptr(non_reentrant_ptr_) { *non_reentrant_ptr = function; }
        ~NonReentrantScope() { *non_reentrant_ptr = nullptr; }

    private:
        const char **non_reentrant_ptr;
    };

    void ip_addr_ntoa(char *buffer, size_t buffer_length, ip_addr_t *address);
};
