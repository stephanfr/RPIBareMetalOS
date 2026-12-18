// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The network stack's limits in this kernel.  The kernel's makefiles build minimaltcpip with it, and everything that
//      includes the library's headers must see it too.
//
//  Each board chooses its TCP buffers' sizes, PlatformInfo::GetTcpBufferSizes(): the two here are only what create()
//      would use if given none, which must still hold twice MAX_TCP_READ.

namespace minimaltcpip
{
    struct configured_limits : default_limits
    {
        static constexpr size_t   MAX_TCP_READ = 16384;
        static constexpr size_t   TCP_SEND_BUFFER = 65536;
        static constexpr size_t   TCP_RECEIVE_BUFFER = 65536;
        static constexpr size_t   TCP_OUT_OF_ORDER_RANGES = 16;
    };
} // namespace minimaltcpip
