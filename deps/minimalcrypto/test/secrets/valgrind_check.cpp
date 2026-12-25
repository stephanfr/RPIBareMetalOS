// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  Run under Valgrind, which reports every branch and every index that depends on bytes marked as uninitialised.  The
//      secret is marked so, and with it all that is made of it.  "leak" adds one on purpose, to show that they are seen.

#include <valgrind/memcheck.h>

#include <stdio.h>

#include "secret_operations.h"

int main(int argc, char **)
{
    uint8_t secret[minimalcrypto::SECRET_SIZE];

    for (size_t i = 0; i < sizeof(secret); i++)
    {
        secret[i] = static_cast<uint8_t>(17 * i);
    }

    VALGRIND_MAKE_MEM_UNDEFINED(secret, sizeof(secret));

    uint8_t result = minimalcrypto::use_secrets(secret);

    if ((argc > 1) && (minimalcrypto::opaque(result) == 0))
    {
        puts("A leak on purpose");
    }

    VALGRIND_MAKE_MEM_DEFINED(&result, sizeof(result));
    printf("Used the secrets: %u\n", result);

    return 0;
}
