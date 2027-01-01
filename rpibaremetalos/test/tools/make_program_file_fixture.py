#!/usr/bin/env python3
# Copyright 2026 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

"""Makes a driver's file from a compiled record, signs it with the test key, and writes it as the C++ header that
program_file_test.cpp checks."""

import os
import subprocess
import sys
import tempfile

HEADER_SIZE = 0x80
VERSION_OFFSET = 0x84
IMAGE = bytes((3 * i + 5) & 0xFF for i in range(100))

tool, key, record, output = sys.argv[1:]

with open(record, 'rb') as record_file:
    unsigned = bytes(HEADER_SIZE) + record_file.read() + IMAGE

with tempfile.TemporaryDirectory() as directory:
    unsigned_path, signed_path = os.path.join(directory, 'unsigned'), os.path.join(directory, 'signed')

    with open(unsigned_path, 'wb') as unsigned_file:
        unsigned_file.write(unsigned)

    subprocess.run([sys.executable, tool, 'sign', '--key', key, '--key-id', '1', '--type', 'program', '--image-version-at',
                    hex(VERSION_OFFSET), '--header-offset', '0', unsigned_path, signed_path], check=True)

    with open(signed_path, 'rb') as signed_file:
        signed = signed_file.read()

with open(output, 'w') as header:
    header.write('#pragma once\n\n#include <stdint.h>\n\n')
    header.write(f"inline constexpr uint8_t PROGRAM_FILE_FIXTURE[] = {{{', '.join(map(str, signed))}}};\n")
