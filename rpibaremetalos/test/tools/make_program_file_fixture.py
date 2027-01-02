#!/usr/bin/env python3
# Copyright 2026 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

"""Makes two drivers' files from their binary records, signs them with the test key, and writes them as the C++ header
that program_file_test.cpp checks: one of a driver that the kernel knows, and one of a driver that it doesn't.  With them
go two that are signed as well, but wrong: one whose record has a byte after its entries, and one that ends with its
record."""

import os
import subprocess
import sys
import tempfile

HEADER_SIZE = 0x80
VERSION_OFFSET = 0x84
IMAGE = bytes((3 * i + 5) & 0xFF for i in range(100))

tool, key, record, new_record, output = sys.argv[1:]

with open(record, 'rb') as record_file:
    record_bytes = record_file.read()

with open(new_record, 'rb') as record_file:
    new_record_bytes = record_file.read()


def signed(contents, directory):
    unsigned_path, signed_path = os.path.join(directory, 'unsigned'), os.path.join(directory, 'signed')

    with open(unsigned_path, 'wb') as unsigned_file:
        unsigned_file.write(bytes(HEADER_SIZE) + contents)

    subprocess.run([sys.executable, tool, 'sign', '--key', key, '--key-id', '1', '--type', 'program', '--image-version-at',
                    hex(VERSION_OFFSET), '--header-offset', '0', unsigned_path, signed_path], check=True)

    with open(signed_path, 'rb') as signed_file:
        return signed_file.read()


files = {'PROGRAM_FILE_FIXTURE': record_bytes + IMAGE,
         'NEW_PROGRAM_FILE_FIXTURE': new_record_bytes + IMAGE,
         'SIGNED_BAD_RECORD_FIXTURE': record_bytes[:-1] + b'\1' + IMAGE,
         'SIGNED_WITHOUT_IMAGE_FIXTURE': record_bytes}

with open(output, 'w') as header, tempfile.TemporaryDirectory() as directory:
    header.write('#pragma once\n\n#include <stdint.h>\n\n')

    for name, contents in files.items():
        header.write(f"inline constexpr uint8_t {name}[] = {{{', '.join(map(str, signed(contents, directory)))}}};\n")
