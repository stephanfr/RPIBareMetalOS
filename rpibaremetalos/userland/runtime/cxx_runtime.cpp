// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  What C++ needs at EL0 that libstdc++ would give: a driver is built with no exceptions, no RTTI and no heap, and
//      its global constructors run from crt0.S before main().

#include "system_calls.h"

extern "C" void __cxa_pure_virtual()
{
    sc_Write("EL0: a pure virtual function was called\n");
    sc_Exit();

    for (;;)
    {
    }
}
