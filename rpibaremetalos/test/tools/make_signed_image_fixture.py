#!/usr/bin/env python3
# Copyright 2026 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

"""Signs a small image with crypto/tools/signing_tool.py and the test key, and writes it as the C++ header that
signed_image_test.cpp checks: so the tool and SignedImageVerify are tested against each other."""

import os
import subprocess
import sys
import tempfile

SIZE = 700
HEADER_OFFSET = 0x40
HEADER_SIZE = 0x80

tool, key, output = sys.argv[1:]

image = bytearray((7 * i + 1) & 0xFF for i in range(SIZE))
image[HEADER_OFFSET:HEADER_OFFSET + HEADER_SIZE] = bytes(HEADER_SIZE)

with tempfile.TemporaryDirectory() as directory:
    unsigned, signed = os.path.join(directory, 'unsigned'), os.path.join(directory, 'signed')

    with open(unsigned, 'wb') as image_file:
        image_file.write(image)

    subprocess.run([sys.executable, tool, 'sign', '--key', key, '--key-id', '1', '--type', 'hypervisor', '--image-version',
                    '5', '--header-offset', hex(HEADER_OFFSET), unsigned, signed], check=True)

    with open(signed, 'rb') as image_file:
        image = image_file.read()

with open(output, 'w') as header:
    header.write(f'#pragma once\n\n#include <stdint.h>\n\ninline constexpr uint32_t FIXTURE_HEADER_OFFSET = {HEADER_OFFSET};\n')
    header.write(f"inline constexpr uint8_t FIXTURE_IMAGE[] = {{{', '.join(map(str, image))}}};\n")
