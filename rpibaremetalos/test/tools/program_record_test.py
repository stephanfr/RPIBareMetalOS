#!/usr/bin/env python3
# Copyright 2027 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

"""Tests for userland/tools/program_record.py.  Run them from rpibaremetalos:

    python3 test/tools/program_record_test.py
"""

import glob
import importlib.util
import os
import struct
import subprocess
import sys
import tempfile
import unittest

TOOL = 'userland/tools/program_record.py'
UAPI = 'include/uapi'
RECORD = 'record.record'


def load_tool():
    """The tool as a module, so that the tests call its functions and not its command line."""
    spec = importlib.util.spec_from_file_location('program_record', TOOL)
    tool = importlib.util.module_from_spec(spec)
    sys.modules['program_record'] = tool
    spec.loader.exec_module(tool)
    return tool


program_record = load_tool()
constants = program_record.load_constants(UAPI)


def attribute(name, value_type, value=b''):
    """One ProgramRecordAttribute by hand: what include/uapi/program_record.h says it is."""
    return struct.pack('<16sHH', name.encode().ljust(16, b'\0'), value_type, len(value)) + value


def entry(type_number, name, attributes):
    """One ProgramRecordEntry by hand, its attributes after it."""
    body = b''.join(attributes)
    return struct.pack('<HH', type_number, 36 + len(body)) + name.encode().ljust(32, b'\0') + body


SAMPLE_TEXT = ('program recordtest service version 7\n'
               'memory 2 MB\n'
               'state-layout 3\n'
               'serve filesystem memory 64 KB label\n'
               'serve test-capability max 64KB\n'
               'channel network note "a # not a comment"\n'
               'channel usb flag\n'
               'channel serial directory /etc/serial\n'
               'system control limit 12\n')

SAMPLE_RECORD = (7, 'service', 'recordtest', 2 * 1024 * 1024, 3, (
    ('serve', 'filesystem', (('memory', 'number', 64 * 1024), ('label', 'none', None))),
    ('serve', 'test-capability', (('max', 'number', 64 * 1024),)),
    ('channel', 'network', (('note', 'text', 'a # not a comment'),)),
    ('channel', 'usb', (('flag', 'none', None),)),
    ('channel', 'serial', (('directory', 'text', '/etc/serial'),)),
    ('system', 'control', (('limit', 'number', 12),)),
))

SAMPLE_ENTRIES = b''.join((
    entry(constants['PROGRAM_ENTRY_SERVE'], 'filesystem',
          (attribute('memory', constants['PROGRAM_VALUE_NUMBER'], struct.pack('<Q', 64 * 1024)),
           attribute('label', constants['PROGRAM_VALUE_NONE']))),
    entry(constants['PROGRAM_ENTRY_SERVE'], 'test-capability',
          (attribute('max', constants['PROGRAM_VALUE_NUMBER'], struct.pack('<Q', 64 * 1024)),)),
    entry(constants['PROGRAM_ENTRY_CHANNEL'], 'network',
          (attribute('note', constants['PROGRAM_VALUE_TEXT'], b'a # not a comment'),)),
    entry(constants['PROGRAM_ENTRY_CHANNEL'], 'usb',
          (attribute('flag', constants['PROGRAM_VALUE_NONE']),)),
    entry(constants['PROGRAM_ENTRY_CHANNEL'], 'serial',
          (attribute('directory', constants['PROGRAM_VALUE_TEXT'], b'/etc/serial'),)),
    entry(constants['PROGRAM_ENTRY_SYSTEM'], 'control',
          (attribute('limit', constants['PROGRAM_VALUE_NUMBER'], struct.pack('<Q', 12)),)),
))


def sample_data():
    """The whole record of SAMPLE_TEXT, put together here by hand."""
    size = constants['PROGRAM_FILE_IMAGE_OFFSET'] - constants['PROGRAM_FILE_RECORD_OFFSET']
    header = struct.pack('<IIII', constants['PROGRAM_RECORD_MAGIC'], 7, constants['USER_ABI_VERSION'],
                         constants['PROGRAM_KIND_SERVICE'])
    header += b'recordtest'.ljust(32, b'\0')
    header += struct.pack('<QII', 2 * 1024 * 1024, 3, len(SAMPLE_ENTRIES))

    return header + SAMPLE_ENTRIES + b'\0' * (size - len(header) - len(SAMPLE_ENTRIES))


SAMPLE_DATA = sample_data()
SAMPLE_USED = constants['PROGRAM_RECORD_FIXED_SIZE'] + len(SAMPLE_ENTRIES)

#  Each is refused, and says why: the line it is on, and a word of the reason.
REFUSALS = (
    ('an unterminated quote', 'program t service version 1\nchannel a note "oops\n', 2, 'quote'),
    ('a quote within a word', 'program t service version 1\nchannel a na"me\n', 2, 'quote'),
    ('a # within a path', 'program t service version 1\nchannel a path /etc/#b\n', 2, 'within'),
    ('a # right after a quoted text', 'program t service version 1\nchannel a path "/etc"#b\n', 2, 'within'),
    ('an empty quoted text as a value', 'program t service version 1\nchannel a note ""\n', 2, 'printable'),
    ('a number with letters after it', 'program t service version 1\nchannel a size 64x\n', 2, 'number'),
    ('an attribute starting with a digit', 'program t service version 1\nchannel a 1size\n', 2, 'attribute'),
    ('an upper-case name', 'program Test service version 1\n', 1, 'usable'),
    ('a name of 32 characters', 'program ' + 'n' * 32 + ' service version 1\n', 1, 'usable'),
    ('an attribute name of 16 characters', 'program t service version 1\nchannel a ' + 'a' * 16 + '\n', 2,
     'attribute'),
    ('memory of 0', 'program t service version 1\nmemory 0\n', 2, 'pages'),
    ('memory that is not whole pages', 'program t service version 1\nmemory 4097\n', 2, 'pages'),
    ('memory twice', 'program t service version 1\nmemory 4 KB\nmemory 4 KB\n', 3, 'at most'),
    ('memory in a driver', 'program t driver version 1\nmemory 4 KB\n', 2, 'driver'),
    ('state-layout of 0', 'program t service version 1\nstate-layout 0\n', 2, 'layout'),
    ('state-layout twice', 'program t service version 1\nstate-layout 1\nstate-layout 2\n', 3, 'at most'),
    ('a device in a service', 'program t service version 1\ndevice uart\n', 2, 'device'),
    ('a device in an application', 'program t application version 1\ndevice uart\n', 2, 'device'),
    ('a serve in an application', 'program t application version 1\nserve filesystem\n', 2, 'application'),
    ('a system in a driver', 'program t driver version 1\nsystem control\n', 2, 'system'),
    ('an entry that repeats another', 'program t service version 1\nchannel a\nchannel a\n', 3, 'repeats'),
    ('program twice', 'program t service version 1\nchannel a\nprogram u service version 1\n', 3, 'once'),
    ('program not first', 'memory 4 KB\nprogram t service version 1\n', 1, 'first'),
    ('an unknown item', 'program t service version 1\nfrobnicate a\n', 2, 'unknown'),
    ('an unknown kind', 'program t daemon version 1\n', 1, 'kind'),
    ('version of 0', 'program t service version 0\n', 1, 'version'),
    ('version of 2**32', 'program t service version 4294967296\n', 1, 'version'),
    ('a number of 2**64', 'program t service version 1\nchannel a size 18446744073709551616\n', 2, 'fit'),
    ('memory as a with-tests entry', 'program t service version 1\nwith-tests memory 4 KB\n', 2, 'expected'),
)

REFUSED_BY_COMMAND_LINE = ('program t service version 1\nchannel a note "oops\n',
                           'program t driver version 1\nmemory 4 KB\n',
                           'program t service version 1\nwith-tests memory 4 KB\n',
                           'program t daemon version 1\n')


class ProgramRecordTest(unittest.TestCase):
    """parse() ends in sys.exit, so a refusal is a SystemExit whose message is 'FILE:LINE: why'."""

    def refusal(self, text, with_tests=True, path=RECORD):
        with self.assertRaises(SystemExit) as caught:
            program_record.parse(text, path, with_tests, constants)

        return str(caught.exception)

    def assert_refused(self, text, line, word, with_tests=True):
        message = self.refusal(text, with_tests)
        self.assertTrue(message.startswith(f'{RECORD}:{line}: '), message)
        self.assertIn(word, message)

    def assert_same_bytes(self, record, path=RECORD):
        """What 'show' writes must make 'make' turn back into the very same bytes."""
        text = ''.join(f'{line}\n' for line in program_record.record_lines(record))
        again = program_record.parse(text, path, True, constants)

        self.assertEqual(program_record.encode(again, constants), program_record.encode(record, constants))

    def test_a_full_record_is_the_bytes_the_header_says(self):
        record = program_record.parse(SAMPLE_TEXT, RECORD, True, constants)

        self.assertEqual((record.version, record.kind, record.name, record.max_heap, record.state_layout),
                         SAMPLE_RECORD[:5])
        self.assertEqual(tuple((entry.type, entry.name,
                                tuple((item.name, item.value_type, item.value) for item in entry.attributes))
                               for entry in record.entries),
                         SAMPLE_RECORD[5])
        self.assertEqual(len(SAMPLE_DATA), constants['PROGRAM_FILE_IMAGE_OFFSET']
                         - constants['PROGRAM_FILE_RECORD_OFFSET'])
        self.assertEqual(program_record.encode(record, constants), SAMPLE_DATA)
        self.assertEqual(program_record.decode(SAMPLE_DATA, constants), record)

    def test_with_tests_entries_are_left_out_but_still_checked(self):
        text = ('program wtest service version 1\n'
                'channel network\n'
                'with-tests channel test-nic\n'
                'with-tests serve test-note note "a # b"\n')

        without = program_record.parse(text, RECORD, False, constants)
        both = program_record.parse(text, RECORD, True, constants)

        self.assertEqual([item.name for item in without.entries], ['network'])
        self.assertEqual([item.name for item in both.entries], ['network', 'test-nic', 'test-note'])
        self.assertNotEqual(program_record.encode(without, constants), program_record.encode(both, constants))

        for with_tests in (False, True):
            self.assert_refused('program wtest service version 1\nwith-tests device nope\n', 2, 'device',
                                with_tests)
            self.assert_refused('program wtest service version 1\nwith-tests channel a size 1x\n', 2, 'number',
                                with_tests)

    def test_a_run_line_is_an_entry_of_its_name_and_nothing_else(self):
        text = ('program runner service version 1\n'
                'run at-boot\n'
                'run background\n')
        record = program_record.parse(text, RECORD, True, constants)
        fixed = constants['PROGRAM_RECORD_FIXED_SIZE']

        self.assertEqual([(item.type, item.name, item.attributes) for item in record.entries],
                         [('run', 'at-boot', []), ('run', 'background', [])])

        entries = (entry(constants['PROGRAM_ENTRY_RUN'], 'at-boot', ())
                   + entry(constants['PROGRAM_ENTRY_RUN'], 'background', ()))
        data = program_record.encode(record, constants)

        self.assertEqual(data[fixed:fixed + len(entries)], entries)
        self.assertEqual(program_record.decode(data, constants), record)
        self.assertEqual(list(program_record.record_lines(record)),
                         ['program runner service version 1', 'run at-boot', 'run background'])
        self.assert_same_bytes(record)

    def test_a_run_line_of_an_application_is_refused(self):
        for with_tests in (False, True):
            self.assert_refused('program t application version 1\nrun at-boot\n', 2, 'run', with_tests)
            self.assert_refused('program t application version 1\nwith-tests run at-boot\n', 2, 'run', with_tests)

    def test_parse_refuses_and_says_why(self):
        for description, text, line, word in REFUSALS:
            with self.subTest(description):
                self.assert_refused(text, line, word)

        for text in ('', '# only a comment\n'):
            with self.assertRaises(SystemExit) as caught:
                program_record.parse(text, RECORD, True, constants)

            self.assertEqual(str(caught.exception), f'{RECORD}: no "program" item')

    def test_what_one_short_of_a_limit_accepts(self):
        record = program_record.parse('program ' + 'n' * 31 + ' service version 1\n', RECORD, True, constants)
        self.assertEqual(record.name, 'n' * 31)

        record = program_record.parse('program t service version 1\nchannel a ' + 'a' * 15 + '\n', RECORD,
                                      True, constants)
        self.assertEqual(record.entries[0].attributes[0].name, 'a' * 15)

        record = program_record.parse('program t service version 1\nchannel a size 18446744073709551615\n', RECORD,
                                      True, constants)
        self.assertEqual(record.entries[0].attributes[0].value, 2 ** 64 - 1)

    def test_entries_fill_the_record_and_no_more(self):
        limit = constants['PROGRAM_RECORD_MAX_ENTRIES']
        channels = '\n'.join(f'channel chan-{number}' for number in range(limit))
        text = f'program t service version 1\n{channels}\n'

        self.assertEqual(len(program_record.parse(text, RECORD, True, constants).entries), limit)
        self.assert_refused(f'{text}channel chan-{limit}\n', limit + 2, 'too many')

        note = 'a' * (constants['PROGRAM_FILE_IMAGE_OFFSET'] - constants['PROGRAM_FILE_RECORD_OFFSET']
                      - constants['PROGRAM_RECORD_FIXED_SIZE'])
        self.assert_refused(f'program t service version 1\nchannel a note "{note}"\n', 2, 'do not fit')

    def test_show_writes_text_that_makes_the_same_bytes(self):
        for path in sorted(glob.glob('userland/*/records/*.record')):
            text = program_record.read_text(path)

            for with_tests in (False, True):
                self.assert_same_bytes(program_record.parse(text, path, with_tests, constants), path)

        self.assert_same_bytes(program_record.parse(SAMPLE_TEXT, RECORD, True, constants))

        signed = b'\0' * constants['PROGRAM_FILE_RECORD_OFFSET'] + SAMPLE_DATA
        record = program_record.decode(signed, constants)

        self.assertEqual(record, program_record.parse(SAMPLE_TEXT, RECORD, True, constants))
        self.assertEqual(program_record.encode(record, constants), SAMPLE_DATA)

    def test_decode_refuses_every_cut_off_length(self):
        lengths = list(range(200)) + list(range(200, len(SAMPLE_DATA), 16)) + [len(SAMPLE_DATA) - 1]

        for length in lengths:
            with self.subTest(length=length):
                with self.assertRaises(program_record.RecordError):
                    program_record.decode(SAMPLE_DATA[:length], constants)

    def test_decode_refuses_a_byte_that_is_not_what_encode_makes(self):
        for position in range(SAMPLE_USED):
            for replacement in (0x00, 0x01, 0x7F, 0xFF):
                changed = SAMPLE_DATA[:position] + bytes([replacement]) + SAMPLE_DATA[position + 1:]

                try:
                    record = program_record.decode(changed, constants)
                except (program_record.RecordError, struct.error, UnicodeDecodeError):
                    continue

                self.assertEqual(program_record.encode(record, constants), changed)

    def test_decode_refuses_a_byte_after_the_last_entry(self):
        changed = SAMPLE_DATA[:SAMPLE_USED] + b'\1' + SAMPLE_DATA[SAMPLE_USED + 1:]

        with self.assertRaises(program_record.RecordError) as caught:
            program_record.decode(changed, constants)

        self.assertIn('after the last entry', str(caught.exception))

    def test_decode_refuses_another_abi_version(self):
        abi = (constants['USER_ABI_VERSION'] + 1) % 2 ** 32
        changed = SAMPLE_DATA[:8] + struct.pack('<I', abi) + SAMPLE_DATA[12:]

        with self.assertRaises(program_record.RecordError) as caught:
            program_record.decode(changed, constants)

        self.assertIn('ABI', str(caught.exception))

    def test_make_writes_the_bytes_of_the_first_test(self):
        with tempfile.TemporaryDirectory() as directory:
            source = os.path.join(directory, 'record.record')
            output = os.path.join(directory, 'record.bin')

            with open(source, 'w', encoding='ascii') as record_file:
                record_file.write(SAMPLE_TEXT)

            result = subprocess.run([sys.executable, TOOL, 'make', '--uapi', UAPI, source, output],
                                    capture_output=True)

            self.assertEqual(result.returncode, 0, result.stderr)

            with open(output, 'rb') as made:
                self.assertEqual(made.read(), SAMPLE_DATA)

    def test_make_refuses_without_making_the_file_or_a_traceback(self):
        with tempfile.TemporaryDirectory() as directory:
            for number, text in enumerate(REFUSED_BY_COMMAND_LINE):
                source = os.path.join(directory, f'{number}.record')
                output = os.path.join(directory, f'{number}.bin')

                with open(source, 'w', encoding='ascii') as record_file:
                    record_file.write(text)

                result = subprocess.run([sys.executable, TOOL, 'make', '--uapi', UAPI, source, output],
                                        capture_output=True)

                self.assertNotEqual(result.returncode, 0, text)
                self.assertFalse(os.path.exists(output), text)
                self.assertNotIn(b'Traceback', result.stderr, result.stderr)


if __name__ == '__main__':
    unittest.main()
