#!/usr/bin/env python3
# Copyright 2027 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

"""Turns a program's text record into the binary ProgramRecord that include/uapi/program_record.h defines, and back.
The numbers of the format come from that header.

    program_record.py make --uapi include/uapi [--with-tests] IN.record OUT.bin
    program_record.py show --uapi include/uapi FILE...

The text has one item a line, and a word that begins with '#' starts a comment:

    program NAME driver|service|application version N       the first item
    memory SIZE                                             for sc_Malloc(), such as 4 MB: not a driver's
    state-layout N                                          of what it passes on in a swap
    device NAME [ATTRIBUTE]...                              a driver's only
    serve NAME [ATTRIBUTE]...                               not an application's
    channel NAME [ATTRIBUTE]...
    system NAME [ATTRIBUTE]...                              not a driver's
    run NAME                                                at-boot or background: not an application's
    with-tests ENTRY                                        one of the last five, left out without --with-tests

An attribute is a name, alone or followed by its value: a number (64 KB), a path (/etc) or "text in quotes".  Whether a
device, a channel, a right or an attribute exists is the kernel's to say.

'show' writes what 'make' would turn back into the same bytes.  FILE is a bare record, or a whole signed program file,
whose record is at PROGRAM_FILE_RECORD_OFFSET.
"""

import argparse
import os
import re
import struct
import sys
from dataclasses import dataclass

KINDS = ('driver', 'service', 'application')
ENTRY_TYPES = ('device', 'serve', 'channel', 'system', 'run')
VALUE_TYPES = ('none', 'number', 'text')
UNITS = {'KB': 1024, 'MB': 1024 ** 2, 'GB': 1024 ** 3}
NAME = re.compile(r'[a-z0-9][a-z0-9-]*')
ATTRIBUTE_NAME = re.compile(r'[a-z][a-z0-9-]*')
NUMBER = re.compile(r'\d+(KB|MB|GB)?')
DIGITS = re.compile(r'\d+')
TOKEN = re.compile(r'\s*(?:"(?P<quoted>[^"]*)"(?=\s|$)|(?P<word>[^\s"#]+)(?=\s|$)|#.*$)')
DEFINE = re.compile(r'^#define\s+(\w+)\s+(0[xX][0-9a-fA-F]+|\d+)\b', re.MULTILINE)
PAGE = 4096


class RecordError(Exception):
    pass


@dataclass
class Attribute:
    name: str
    value_type: str
    value: object


@dataclass
class Entry:
    type: str
    name: str
    attributes: list


@dataclass
class Record:
    version: int
    kind: str
    name: str
    max_heap: int
    state_layout: int
    entries: list


def load_constants(uapi):
    values = {}

    for name in ('program_record.h', 'start_information.h'):
        path = os.path.join(uapi, name)

        try:
            with open(path, encoding='ascii') as header:
                text = header.read()
        except OSError as error:
            sys.exit(f'{path}: {error.strerror}')
        except UnicodeDecodeError:
            sys.exit(f'{path}: not ASCII text')

        for match in DEFINE.finditer(text):
            values[match.group(1)] = int(match.group(2), 0)

    names = ['PROGRAM_RECORD_MAGIC', 'USER_ABI_VERSION', 'PROGRAM_NAME_LENGTH', 'PROGRAM_ATTRIBUTE_NAME_LENGTH',
             'PROGRAM_RECORD_MAX_ENTRIES', 'PROGRAM_RECORD_FIXED_SIZE', 'PROGRAM_FILE_RECORD_OFFSET',
             'PROGRAM_FILE_IMAGE_OFFSET']
    names += [f'PROGRAM_KIND_{kind.upper()}' for kind in KINDS]
    names += [f'PROGRAM_ENTRY_{entry.upper()}' for entry in ENTRY_TYPES]
    names += [f'PROGRAM_VALUE_{value.upper()}' for value in VALUE_TYPES]

    for name in names:
        if name not in values:
            sys.exit(f'{name}: not defined in the uapi headers')

    return {name: values[name] for name in names}


def tokenize(line):
    """The line's words, each with whether it was in quotes, up to a comment."""
    words, position = [], 0

    while match := TOKEN.match(line, position):
        position = match.end()

        if match['quoted'] is not None:
            words.append((match['quoted'], True))
        elif match['word'] is not None:
            words.append((match['word'], False))

    if line[position:].strip():
        raise RecordError('a quote without its other one, or a quote or # within a word')

    return words


def number_value(words, index):
    word, quoted = words[index]
    unit, used = '', 1

    if not quoted and index + 1 < len(words) and not words[index + 1][1] and DIGITS.fullmatch(word):
        if words[index + 1][0] in UNITS:
            unit, used = words[index + 1][0], 2
    elif not quoted and (match := NUMBER.fullmatch(word)):
        unit = match.group(1) or ''
    else:
        raise RecordError('not a number')

    value = int(word.removesuffix(unit)) * UNITS.get(unit, 1)

    if value > 2 ** 64 - 1:
        raise RecordError('the number does not fit')

    return value, used


def text_value(text):
    if not text or len(text) > 65535 or any(not 32 <= ord(char) <= 126 for char in text):
        raise RecordError('not printable ASCII text')

    return text


def name_text(field, pattern):
    name, end, rest = field.partition(b'\0')
    name = name.decode('ascii', errors='replace')

    if not end or rest.strip(b'\0') or not pattern.fullmatch(name):
        raise RecordError('the name is malformed')

    return name


def parse_program(words, constants):
    if len(words) != 5 or words[0][0] != 'program' or words[3][0] != 'version':
        raise RecordError('expected program NAME KIND version N')

    _, name, kind, _, version = [word for word, _ in words]

    if kind not in KINDS:
        raise RecordError('the kind is driver, service or application')

    if not NAME.fullmatch(name) or len(name) > constants['PROGRAM_NAME_LENGTH'] - 1:
        raise RecordError('the program name is not usable')

    if not DIGITS.fullmatch(version) or not 1 <= int(version) <= 2 ** 32 - 1:
        raise RecordError('the version is 1 to 2**32-1')

    return int(version), kind, name


def parse_memory(words, kind):
    if kind == 'driver':
        raise RecordError("'memory' is not for a driver")

    if len(words) not in (2, 3):
        raise RecordError('expected memory SIZE')

    value, used = number_value(words, 1)

    if used != len(words) - 1:
        raise RecordError('expected memory SIZE')

    if value <= 0 or value % PAGE:
        raise RecordError('memory is more than 0 and a whole number of pages')

    return value


def parse_layout(words):
    if len(words) != 2 or not DIGITS.fullmatch(words[1][0]):
        raise RecordError('expected state-layout N')

    if not 1 <= int(words[1][0]) <= 2 ** 32 - 1:
        raise RecordError('the layout is 1 to 2**32-1')

    return int(words[1][0])


def parse_attributes(words, index, constants):
    attributes = []

    while index < len(words):
        name, quoted = words[index]

        if quoted or not ATTRIBUTE_NAME.fullmatch(name) or len(name) > constants['PROGRAM_ATTRIBUTE_NAME_LENGTH'] - 1:
            raise RecordError('expected an attribute name')

        index += 1
        attribute = Attribute(name, 'none', None)

        if index < len(words):
            word, quoted = words[index]

            if quoted or word.startswith('/'):
                attribute = Attribute(name, 'text', text_value(word))
                index += 1
            elif word[:1].isdigit():
                number, used = number_value(words, index)
                attribute = Attribute(name, 'number', number)
                index += used

        attributes.append(attribute)

    return attributes


def parse_entry(words, kind, constants):
    if not words or words[0][1] or words[0][0] not in ENTRY_TYPES:
        raise RecordError('expected device, serve, channel, system or run')

    if len(words) < 2 or words[1][1]:
        raise RecordError('expected an entry name')

    name = words[1][0]

    if not NAME.fullmatch(name) or len(name) > constants['PROGRAM_NAME_LENGTH'] - 1:
        raise RecordError('the entry name is not usable')

    if words[0][0] == 'device' and kind != 'driver':
        raise RecordError('a device entry is only in a driver')

    if words[0][0] == 'serve' and kind == 'application':
        raise RecordError('a serve entry is not in an application')

    if words[0][0] == 'system' and kind == 'driver':
        raise RecordError('a system entry is not in a driver')

    if words[0][0] == 'run' and kind == 'application':
        raise RecordError('a run entry is not in an application')

    return Entry(words[0][0], name, parse_attributes(words, 2, constants))


def parse(text, path, with_tests, constants):
    version = kind = name = None
    max_heap = state_layout = 0
    seen_memory = seen_layout = False
    entries, used, seen = [], 0, set()
    capacity = (constants['PROGRAM_FILE_IMAGE_OFFSET'] - constants['PROGRAM_FILE_RECORD_OFFSET']
                - constants['PROGRAM_RECORD_FIXED_SIZE'])

    for number, line in enumerate(text.splitlines(), 1):
        try:
            words = tokenize(line)

            if not words:
                continue

            word = words[0][0]
            entry, include = None, False

            if word == 'program':
                if version is not None:
                    raise RecordError("'program' comes first, and once")

                version, kind, name = parse_program(words, constants)
            elif word == 'memory':
                if version is None:
                    raise RecordError("'program' comes first")

                if seen_memory:
                    raise RecordError("'memory' comes at most once")

                seen_memory = True
                max_heap = parse_memory(words, kind)
            elif word == 'state-layout':
                if version is None:
                    raise RecordError("'program' comes first")

                if seen_layout:
                    raise RecordError("'state-layout' comes at most once")

                seen_layout = True
                state_layout = parse_layout(words)
            elif word in ('with-tests', *ENTRY_TYPES):
                if version is None:
                    raise RecordError("'program' comes first")

                if word == 'with-tests':
                    entry, include = parse_entry(words[1:], kind, constants), with_tests
                else:
                    entry, include = parse_entry(words, kind, constants), True
            else:
                raise RecordError(f'unknown item "{word}"')

            if entry is None or not include:
                continue

            if len(entries) >= constants['PROGRAM_RECORD_MAX_ENTRIES']:
                raise RecordError('there are too many entries')

            key = (entry.type, entry.name, tuple((item.name, item.value_type, item.value) for item in entry.attributes))

            if key in seen:
                raise RecordError('the entry repeats another')

            seen.add(key)

            size = entry_size(entry, constants)

            if used + size > capacity:
                raise RecordError('the entries do not fit in the record')

            used += size
            entries.append(entry)
        except RecordError as error:
            sys.exit(f'{path}:{number}: {error}')

    if version is None:
        sys.exit(f'{path}: no "program" item')

    return Record(version, kind, name, max_heap, state_layout, entries)


def entry_format(constants):
    return f'<HH{constants["PROGRAM_NAME_LENGTH"]}s'


def attribute_format(constants):
    return f'<{constants["PROGRAM_ATTRIBUTE_NAME_LENGTH"]}sHH'


def attribute_value(attribute):
    if attribute.value_type == 'number':
        return struct.pack('<Q', attribute.value)

    if attribute.value_type == 'text':
        return attribute.value.encode('ascii')

    return b''


def entry_size(entry, constants):
    size = struct.calcsize(entry_format(constants))

    for attribute in entry.attributes:
        size += struct.calcsize(attribute_format(constants)) + len(attribute_value(attribute))

    return size


def encode(record, constants):
    entries = b''

    for entry in record.entries:
        attributes = b''

        for attribute in entry.attributes:
            value = attribute_value(attribute)
            attributes += struct.pack(attribute_format(constants),
                                      attribute.name.encode().ljust(constants['PROGRAM_ATTRIBUTE_NAME_LENGTH'], b'\0'),
                                      constants[f'PROGRAM_VALUE_{attribute.value_type.upper()}'], len(value))
            attributes += value

        entries += struct.pack('<HH', constants[f'PROGRAM_ENTRY_{entry.type.upper()}'],
                               struct.calcsize(entry_format(constants)) + len(attributes))
        entries += entry.name.encode().ljust(constants['PROGRAM_NAME_LENGTH'], b'\0') + attributes

    header = struct.pack('<IIII', constants['PROGRAM_RECORD_MAGIC'], record.version, constants['USER_ABI_VERSION'],
                         constants[f'PROGRAM_KIND_{record.kind.upper()}'])
    header += record.name.encode().ljust(constants['PROGRAM_NAME_LENGTH'], b'\0')
    header += struct.pack('<QII', record.max_heap, record.state_layout, len(entries))

    size = constants['PROGRAM_FILE_IMAGE_OFFSET'] - constants['PROGRAM_FILE_RECORD_OFFSET']

    return header + entries + b'\0' * (size - len(header) - len(entries))


def kind_name(number, constants):
    for kind in KINDS:
        if constants[f'PROGRAM_KIND_{kind.upper()}'] == number:
            return kind

    raise RecordError(f'unknown program kind {number}')


def entry_type_name(number, constants):
    for entry in ENTRY_TYPES:
        if constants[f'PROGRAM_ENTRY_{entry.upper()}'] == number:
            return entry

    raise RecordError(f'unknown entry type {number}')


def value_type_name(number, constants):
    for value in VALUE_TYPES:
        if constants[f'PROGRAM_VALUE_{value.upper()}'] == number:
            return value

    raise RecordError(f'unknown attribute value type {number}')


def decode(data, constants):
    magic = struct.pack('<I', constants['PROGRAM_RECORD_MAGIC'])
    offset = 0 if data[:4] == magic else constants['PROGRAM_FILE_RECORD_OFFSET']

    if data[offset:offset + 4] != magic:
        raise RecordError('not a ProgramRecord')

    size = constants['PROGRAM_FILE_IMAGE_OFFSET'] - constants['PROGRAM_FILE_RECORD_OFFSET']

    if len(data) < offset + size:
        raise RecordError('the record is cut off')

    _, version, abi, kind = struct.unpack_from('<IIII', data, offset)

    if abi != constants['USER_ABI_VERSION']:
        raise RecordError(f'the ABI version is {abi}, not {constants["USER_ABI_VERSION"]}')

    kind = kind_name(kind, constants)
    name = name_text(data[offset + 16:offset + 16 + constants['PROGRAM_NAME_LENGTH']], NAME)
    max_heap, state_layout, entries_size = struct.unpack_from('<QII', data, offset + 16 + constants['PROGRAM_NAME_LENGTH'])

    if entries_size > size - constants['PROGRAM_RECORD_FIXED_SIZE']:
        raise RecordError('entries_size reaches beyond the record')

    entry_header = struct.calcsize(entry_format(constants))
    attribute_header = struct.calcsize(attribute_format(constants))
    entries, position = [], offset + constants['PROGRAM_RECORD_FIXED_SIZE']
    end = position + entries_size

    while position < end:
        if end - position < entry_header:
            raise RecordError('an entry is cut off')

        type_number, length = struct.unpack_from('<HH', data, position)

        if length < entry_header or position + length > end:
            raise RecordError('an entry length reaches beyond the record')

        entry = Entry(entry_type_name(type_number, constants), name_text(data[position + 4:position + entry_header], NAME), [])
        entry_end = position + length
        position += entry_header

        while position < entry_end:
            if entry_end - position < attribute_header:
                raise RecordError('an attribute is cut off')

            field, value_type, value_length = struct.unpack_from(attribute_format(constants), data, position)
            position += attribute_header

            if position + value_length > entry_end:
                raise RecordError('an attribute value is cut off')

            value = data[position:position + value_length]
            position += value_length

            attribute_name = name_text(field, ATTRIBUTE_NAME)
            value_name = value_type_name(value_type, constants)

            if value_name == 'none':
                if value_length:
                    raise RecordError('an attribute without a value has bytes')

                entry.attributes.append(Attribute(attribute_name, 'none', None))
            elif value_name == 'number':
                if value_length != 8:
                    raise RecordError('a number value is 8 bytes')

                entry.attributes.append(Attribute(attribute_name, 'number', struct.unpack('<Q', value)[0]))
            else:
                if not value_length:
                    raise RecordError('a text value has no characters')

                entry.attributes.append(Attribute(attribute_name, 'text', text_value(value.decode('ascii'))))

        entries.append(entry)

    record = Record(version, kind, name, max_heap, state_layout, entries)

    if encode(record, constants) != data[offset:offset + size]:
        raise RecordError('there is something after the last entry')

    return record


def memory_text(size):
    for unit in ('GB', 'MB', 'KB'):
        if size % UNITS[unit] == 0:
            return f'{size // UNITS[unit]} {unit}'

    return str(size)


def attribute_text(attribute):
    if attribute.value_type == 'number':
        return f'{attribute.name} {attribute.value}'

    if attribute.value_type == 'none':
        return attribute.name

    text = attribute.value

    if '"' in text:
        raise RecordError('an attribute text may not contain a quote')

    if text.startswith('/') and not any(char in text for char in ' #"'):
        return f'{attribute.name} {text}'

    return f'{attribute.name} "{text}"'


def record_lines(record):
    yield f'program {record.name} {record.kind} version {record.version}'

    if record.max_heap:
        yield f'memory {memory_text(record.max_heap)}'

    if record.state_layout:
        yield f'state-layout {record.state_layout}'

    for entry in record.entries:
        words = [entry.type, entry.name] + [attribute_text(attribute) for attribute in entry.attributes]
        yield ' '.join(words)


def read_text(path):
    try:
        with open(path, encoding='ascii') as record_file:
            return record_file.read()
    except OSError as error:
        sys.exit(f'{path}: {error.strerror}')
    except UnicodeDecodeError:
        sys.exit(f'{path}: not ASCII text')


def make(arguments):
    constants = load_constants(arguments.uapi)
    record = parse(read_text(arguments.input), arguments.input, arguments.with_tests, constants)
    data = encode(record, constants)

    try:
        with open(arguments.output, 'wb') as output_file:
            output_file.write(data)
    except OSError as error:
        sys.exit(f'{arguments.output}: {error.strerror}')


def show(arguments):
    constants = load_constants(arguments.uapi)
    headers = len(arguments.files) > 1

    for path in arguments.files:
        if headers:
            print(f'# {path}')

        try:
            with open(path, 'rb') as record_file:
                record = decode(record_file.read(), constants)

            lines = list(record_lines(record))
        except RecordError as error:
            sys.exit(f'{path}: {error}')
        except OSError as error:
            sys.exit(f'{path}: {error.strerror}')
        except (struct.error, UnicodeDecodeError):
            sys.exit(f'{path}: not a ProgramRecord')

        for line in lines:
            print(line)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(required=True)

    make_parser = commands.add_parser('make')
    make_parser.add_argument('--uapi', required=True)
    make_parser.add_argument('--with-tests', action='store_true')
    make_parser.add_argument('input')
    make_parser.add_argument('output')
    make_parser.set_defaults(run=make)

    show_parser = commands.add_parser('show')
    show_parser.add_argument('--uapi', required=True)
    show_parser.add_argument('files', nargs='+')
    show_parser.set_defaults(run=show)

    arguments = parser.parse_args()
    arguments.run(arguments)


if __name__ == '__main__':
    main()
