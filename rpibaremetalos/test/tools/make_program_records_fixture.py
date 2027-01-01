#!/usr/bin/env python3
# Copyright 2027 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

"""Writes every program's record, as a debug and a release build make it, as the C++ header that program_records_test.cpp
checks."""

import os
import subprocess
import sys
import tempfile

tool, uapi, output, *sources = sys.argv[1:]
rows = []

with tempfile.TemporaryDirectory() as directory:
    binary = os.path.join(directory, 'record')

    for source in sources:
        for with_tests in (True, False):
            subprocess.run([sys.executable, tool, 'make', '--uapi', uapi, *(['--with-tests'] if with_tests else []), source, binary],
                           check=True)

            with open(binary, 'rb') as record_file:
                record = record_file.read().rstrip(b'\0')

            name = os.path.basename(source).removesuffix('.record')
            rows.append(f'    {{"{name}", {str(with_tests).lower()}, {{{", ".join(map(str, record))}}}}},\n')

with open(output, 'w') as header:
    header.write('#pragma once\n\n#include <stdint.h>\n\n#include "uapi/program_record.h"\n\n')
    header.write('struct BuiltRecord\n{\n    const char *file_;\n    bool with_tests_;\n    uint8_t bytes_[sizeof(ProgramRecord)];\n};\n\n')
    header.write('inline constexpr BuiltRecord BUILT_RECORDS[] = {\n')
    header.writelines(rows)
    header.write('};\n')
