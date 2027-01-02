#!/usr/bin/env python3
# Copyright 2024 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style license that can be found
# in the LICENSE file.
#
# QEMU regression test for RPIBareMetalOS.
# Launches the OS under qemu-system-aarch64, exercises the CLI and asserts
# expected output for each command, then halts cleanly.
#
# Runs the suite twice for the requested machine -- the default (relaxed)
# alignment policy with stage-2's device allow-list enforced and the SD card at
# high speed, then strict_align=1 with the allow-list in audit mode, the SD
# card at default speed (sd_speed=default) and the console at 115200 -- so regressions in either are caught.  On raspi3b pass 1 attaches
# a USB stick to the root port and pass 2 puts it behind a hub.
# --release runs a short suite instead, once, on a RELEASE=1 build: that it boots, that its commands work,
# and that the tests and their programs are gone.
# The kernel has a single memory model, so the command line does not name
# one. Board selection in the OS is runtime (MIDR_EL1
# PARTNUM), so the same kernel8.img and sd.img serve every machine.
#
# The armstub is the -kernel image and the kernel is loaded beside it: QEMU boots an ELF
# -kernel as a bare-metal image, which is what starts the cores at EL3 (hw/arm/boot.c:1238-1249).
#
# Usage:
#   python3 qemu_regression_test.py --qemu <qemu-binary> \
#                                   --armstub <supervisor.elf> \
#                                   --kernel <kernel8.img> \
#                                   --bundle <boot_bundle.bin> \
#                                   --bundle-audit <boot_bundle.bin with a hypervisor built for audit mode> \
#                                   --sdimage <sd.img> \
#                                   [--machine raspi3b] [--memory 2G]

import argparse
import os
import sys
import re
import pexpect

from qemu_machines import cpu_flags


PROMPT = '> '

# Seconds a refused boot is watched for output.  A good one prints in well under one.
REFUSAL_WAIT = 4

# Where QEMU's generic loader puts the device tree: below both machines' VideoCore memory, clear of the kernel
DTB_ADDRESS = 0x30000000
BUNDLE_ADDRESS = 0x8000000     # include/boot_bundle_config.h


def hypervisor_abi() -> str:
    """'major.minor' from include/hypervisor_config.h, as the hypervisor reports it."""
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'include', 'hypervisor_config.h')

    with open(path) as config:
        text = config.read()

    major = re.search(r'#define HYPERVISOR_ABI_MAJOR (\d+)', text).group(1)
    minor = re.search(r'#define HYPERVISOR_ABI_MINOR (\d+)', text).group(1)

    return f'{major}.{minor}'


ABI = hypervisor_abi()
BOOT_READY_MARKER = 'Command Line Interface'
TIMEOUT = 60  # seconds to wait for each response

USB_STICK_DIRECT = 'usb: device 1 port 1 high-speed 46f4:0001 class 08/06/50'
USB_HUB = 'usb: device 1 port 1 full-speed 0409:55aa class 09/00/00'          # QEMU's usb-hub: USB 1.1
USB_STICK_BEHIND_HUB = 'usb: device 2 port 1.1 full-speed 46f4:0001 class 08/06/50'
USB_BOOT_LINES = {'direct': ('usb: root port connected, high-speed', USB_STICK_DIRECT),
                  'hub': ('usb: root port connected, full-speed', USB_HUB, USB_STICK_BEHIND_HUB)}
USB_CORE_LINE = 'usb: DWC2 core 4f54294a, 8 host channels'
USB_DEVICES = {'direct': 1, 'hub': 2}


def contains_in_order(text: str, expected: str) -> bool:
    """True if 'expected' appears in 'text' as a subsequence.

    Two drivers starting at boot write to the console at once with no lock between them, so
    their lines can interleave character by character.  Each line's own characters stay in
    order, so a subsequence check still verifies the line was printed.
    """
    position = 0

    for ch in text:
        if position < len(expected) and ch == expected[position]:
            position += 1

    return position == len(expected)


def is_interleaving_of_two(text: str, expected: str) -> bool:
    """True if text can be split into two copies of expected, characters in order.

    Two tasks writing to the console at once have no lock between them, so their lines come
    out shuffled together character by character.  Each task's own characters stay in order,
    which is exactly what this checks (a small DP over how much of each copy has been seen).
    Anything else -- a different message such as ALIASED, one task missing, extra output -- is
    not a shuffle of two copies and returns False.
    """
    n = len(expected)

    if len(text) != 2 * n:
        return False

    states = {(0, 0)}

    for ch in text:
        states = ({(i + 1, j) for i, j in states if i < n and expected[i] == ch} |
                  {(i, j + 1) for i, j in states if j < n and expected[j] == ch})

        if not states:
            return False

    return (n, n) in states


def case4_result_ok(output: str) -> bool:
    """Both case 4 tasks reported 'isolated', whether or not their lines interleaved."""
    match = re.search(r'-- case 4 \(heap isolation, x2\)(.*?)(?:-- case |(?:PASS|FAIL): user task test)',
                      output, re.S)

    if match is None:
        return False

    # Console output is CR/LF-terminated and the two lines can split anywhere, so compare with
    # all whitespace removed.
    return is_interleaving_of_two(re.sub(r'\s+', '', match.group(1)), 'case4:isolated')


def run(qemu: str, armstub: str, kernel: str, bundle: str, sdimage: str,
        machine: str = 'raspi3b',
        memory: str = '',
        extra_cmdline: str = '',
        dtb: str = '',
        usb: str = '',
        baud: int = 57600,
        audit: bool = False) -> int:
    # Every pass asks for audit mode; only a hypervisor built for it agrees
    extra_cmdline += ' stage2=audit'
    # QEMU loads the supervisor's ELF over the word the firmware would fill, so the address goes on the command line
    if dtb:
        extra_cmdline += f' devicetree={DTB_ADDRESS:#x}'

    # A 16 MB zero-filled USB stick: 'direct' on the root port (port=1 is required: without it QEMU inserts a
    # full-speed hub), 'hub' behind QEMU's full-speed usb-hub.  The image is temporary and removed after the run.
    usb_image = None
    usb_args = ''
    if usb and machine == 'raspi3b':
        import tempfile
        handle, usb_image = tempfile.mkstemp(prefix='usbstick-', suffix='.img')
        os.close(handle)
        with open(usb_image, 'wb') as stick:
            stick.truncate(16 * 1024 * 1024)
        if usb == 'direct':
            usb_args = f' -drive if=none,id=usbstick,format=raw,file={usb_image} -device usb-storage,drive=usbstick,port=1'
        elif usb == 'hub':
            usb_args = (f' -drive if=none,id=usbstick,format=raw,file={usb_image}'
                        f' -device usb-hub,port=1 -device usb-storage,drive=usbstick,port=1.1')

    cmd = (
        f'{qemu} -M {machine}'
        f'{cpu_flags(machine)}'
        f'{f" -m {memory}" if memory else ""}'
        f' -kernel {armstub}'
        f' -device loader,file={kernel},addr=0x80000,force-raw=on'
        f' -device loader,file={bundle},addr={BUNDLE_ADDRESS:#x},force-raw=on'
        f'{f" -device loader,file={dtb},addr={DTB_ADDRESS:#x},force-raw=on" if dtb else ""}'
        f' -drive file={sdimage},if=sd,format=raw'
        f'{usb_args}'
        f' -serial stdio'
        f' -display none'
        f' -no-reboot'
        f' -append "console=ttys0,{baud} host=qemu{extra_cmdline}"'
    )

    print(f'Launching: {cmd}')
    child = pexpect.spawn(cmd, encoding='utf-8', timeout=TIMEOUT)
    child.logfile = sys.stdout

    failures = 0

    def check(label: str, output: str, *expected: str) -> None:
        nonlocal failures
        for text in expected:
            if text not in output:
                print(f'\nFAIL [{label}]: expected "{text}" not found in output')
                failures += 1
            else:
                print(f'\nPASS [{label}]: found "{text}"')

    def send_command(command: str, timeout: int = TIMEOUT) -> str:
        child.sendline(command)
        child.expect(PROMPT, timeout=timeout)
        return child.before

    try:
        # Wait for the OS to boot and reach the CLI prompt
        # A driver starting at the same time can write into the middle of either marker, or of the first prompt
        child.expect(f'Starting the command line|{BOOT_READY_MARKER}', timeout=TIMEOUT)
        boot_output = child.before
        if child.expect([PROMPT, pexpect.TIMEOUT], timeout=10) == 1:
            child.sendline('')
            child.expect(PROMPT, timeout=TIMEOUT)
        prompt_output = child.before

        # The hypervisor's banner is the first output, ahead of the kernel's
        hyp_banner = boot_output.find('HYP: hypervisor v0.')
        kernel_banner = boot_output.find('SEF RPI Bare Metal OS')
        if hyp_banner < 0 or kernel_banner < 0 or hyp_banner > kernel_banner:
            print('\nFAIL [boot]: expected "HYP: hypervisor v0." before "SEF RPI Bare Metal OS"')
            failures += 1
        else:
            print('\nPASS [boot]: hypervisor banner precedes the kernel banner')

        check('boot', boot_output, 'Signatures checked at EL3: hypervisor in ')

        # The kernel's first calls into EL2: the version query and a console write through hvc
        check('boot', boot_output, 'Hypervisor v0.', 'HYP console: hello from EL1', 'Stage-2 protection enabled',
              'HYP S2: VideoCore memory 0x', 'HYP: trusts the public TEST KEY',
              'Stage-2 lockdown done', 'Stage-2 AUDIT mode' if audit else 'Stage-2 audit mode refused: -1')

        # The console runs at the command line's speed, read back from the UART's divisors, whose rounding is under 1%.
        # QEMU's serial port ignores it.
        speed = re.search(r'Console speed: (\d+) baud \((\d+) requested\)', boot_output)
        if speed is None or int(speed.group(2)) != baud or abs(int(speed.group(1)) - baud) > baud / 100:
            print(f'\nFAIL [boot]: expected a console speed of {baud}, got "{speed.group(0) if speed else "no speed line"}"')
            failures += 1
        else:
            print(f'\nPASS [boot]: found "{speed.group(0)}"')

        screen = re.search(r'Screen: [1-9]\d*x[1-9]\d*, (16|32) bits per pixel', boot_output)
        if screen is None:
            print('\nFAIL [boot]: no line with the size of the screen')
            failures += 1
        else:
            print(f'\nPASS [boot]: found "{screen.group(0)}"')

        # The USB driver: the Pi 3's DWC2 core, identified at start; the Pi 4 and Pi 5 have no USB device.  The
        # driver is read from the SD card once that is mounted, so its lines come around or after the CLI's first prompt.
        if machine == 'raspi3b':
            seen = boot_output + prompt_output
            # The port reset, then each device enumerated: QEMU's usb-storage is 46f4:0001, a mass-storage BOT
            # interface (class 08/06/50).  Behind the hub it is found by polling the hub's ports, every 250 ms.
            for line in (USB_CORE_LINE, *USB_BOOT_LINES.get(usb, ())):
                if line in seen:
                    print(f'\nPASS [boot]: found "{line}"')
                    continue
                try:
                    child.expect_exact(line, timeout=10)
                    seen += child.before + line
                    print(f'\nPASS [boot]: found "{line}"')
                except pexpect.TIMEOUT:
                    # Written while the CLI printed its banner and prompt, the line is there but not in one piece
                    if contains_in_order(seen[-400:] + child.before, line):
                        print(f'\nPASS [boot]: found "{line}", interleaved')
                        continue
                    print(f'\nFAIL [boot]: expected "{line}" not found in output')
                    failures += 1
            if usb not in USB_BOOT_LINES:
                if 'usb: root port connected' in seen:
                    print('\nFAIL [boot]: a device connected with no stick attached')
                    failures += 1
                else:
                    try:
                        child.expect('usb: root port connected', timeout=1)
                        print('\nFAIL [boot]: a device connected with no stick attached')
                        failures += 1
                    except pexpect.TIMEOUT:
                        print('\nPASS [boot]: no device on the root port')
        else:
            if 'usb: DWC2 core' in boot_output:
                print('\nFAIL [boot]: a usb driver started on a board without a USB controller')
                failures += 1
            else:
                print('\nPASS [boot]: no usb driver on this board')

        # The device tree: the board's, from the generic loader, or none at all
        if dtb:
            check('boot', boot_output, f'Device tree: {os.path.getsize(dtb)} bytes from {DTB_ADDRESS:#x}')
            output = send_command('show devicetree')
            check('show devicetree', output, f'/ ({os.path.getsize(dtb)} bytes', 'model = "Raspberry Pi', 'cpus/', 'aliases/')
            output = send_command('show devicetree serial0')
            check('show devicetree', output, 'compatible = "', 'reg = <0x')
            output = send_command('show devicetree /cpus/cpu')
            check('show devicetree', output, 'device_type = "cpu"')
            output = send_command('show devicetree /no/such/node')
            check('show devicetree', output, 'No node /no/such/node')
        else:
            check('boot', boot_output, 'Device tree at 0: none passed by the firmware')
            output = send_command('show devicetree')
            check('show devicetree', output, 'No device tree: none passed by the firmware')

        # list filesystems
        output = send_command('list filesystems')
        check('list filesystems', output, 'Filesystem:')

        # A command of the command line's own without its second word, and with one it doesn't have; and one that nobody has
        for command, expected in (('list', 'Incomplete Command'), ('list nothing', 'Unrecognized token: nothing'), ('nothing', 'Unrecognized token: nothing')):
            check(command, send_command(command), expected)

        # list tasks
        output = send_command('list tasks')
        check('list tasks', output, 'Tasks:', 'Kernel Main Task', 'Idle Task', 'CLI')

        # Backspace as Ctrl-H, and keys that show nothing: the left arrow and Delete
        output = send_command('lisx\bt ta\x1b[Ds\x1b[3~ks')
        check('command line editing', output, 'Tasks:', 'Kernel Main Task')

        # show diagnostics
        output = send_command('show diagnostics')
        check('show diagnostics', output, 'Board Info:', 'RPI Version:')

        # hypervisor version / test hypervisor — the HVC ABI from EL1.  The 100-byte line goes through EL2 in three
        # chunks, so finding it whole shows they arrived intact and in order; nothing may print for the rejected
        # 49-byte write or the empty one.
        output = send_command('hypervisor version')
        check('hypervisor version', output, 'Hypervisor v0.', '(ABI 1.')

        output = send_command('test hypervisor')
        long_line = 'HYP console 100: ' + ''.join(str(i % 10) for i in range(82))
        check('test hypervisor', output, 'PASS: hypervisor test', long_line, 'mailbox call through EL2: ')
        if 'FAIL!!!' in output:
            print('\nFAIL [test hypervisor]: a rejected or empty console write printed')
            failures += 1

        # test stage2 -- the hypervisor's memory faults from EL1 and from EL0, and EL2 reports each fault.  Run again
        # after the live update, which must keep stage-2 on.
        def check_stage2(label: str) -> None:
            nonlocal failures
            output = send_command('test stage2')
            check(label, output, 'HYP S2 AUDIT core=' if audit else 'reason=blocked',
                  'stage-2 allow-list in AUDIT mode' if audit else 'stage-2 allow-list enforced')
            check(label, output, 'PASS: stage2 test', 'reason=firmware', 'reason=videocore', 'framebuffer: 2 buffer(s)', 'reason=hypervisor', 'reason=pool',
                  'HYP S2 FAULT core=', ' el=0 write ipa=0x7F000', 'reason=mediated refused',
                  'reason=mediated device-fault', 'reason=mediated not-emulable', 'case 17: mediated echo OK', 'mediated access: ', 'device transfer: ',
                  'SD read through EL2: ',
                  'ipa=0x' + ('3F00B898' if machine == 'raspi3b' else 'FE00B898') + ' ')
            if 'case 16: NOT KILLED' in output:
                print(f'\nFAIL [{label}]: a user task wrote to a page stage-2 blocks')
                failures += 1
            if 'HYP SDHCI' in output:
                print(f'\nFAIL [{label}]: the SD driver asked for DMA')
                failures += 1

        check_stage2('test stage2')

        # test drivers -- a service process opens the test timer, has its interrupts forwarded, and gives it back on
        # exit; another serves the test-echo channel for the kernel's calls, and exits holding one.  Other processes call that
        # channel, and one is killed in a call.  Second owners and
        # processes without the capability are refused.  Then the program manager runs the test-echo driver,
        # restarts it after two crashes and a kill when it hangs, and kills it to stop it, then starts, crashes and
        # stops it again.  Starts and a swap from files the kernel must refuse, and a start from a missing one, come next.  Last, the HWRNG entity reads
        # through the hw-rng driver, which is killed and restarted.  QEMU's raspi4b has no RNG200, so there the kernel's
        # software generator serves and no hw-rng driver runs.  Then the console driver is killed: what the CLI writes
        # while it restarts goes out through EL2, and every command after this one is typed through its successor.  The video
        # driver is swapped, then stopped and the screen blanked: the next one draws the text again.  Last,
        # the sd-card driver is killed during a 1 MB read, which fails if the driver held a call of it; the next waits for its successor, and every
        # file read after this goes through it.
        # On raspi3b the usb driver is killed too, 50 ms into back-to-back reads of the stick: a read fails, its
        # successor enumerates the bus again and lists what it listed, and the next read returns what the stick held.
        output = send_command('test drivers', timeout=120)
        # A 1 MB read is many calls: only the one the driver held fails, so a kill between two of them fails none
        killed_reads = output.count('sd-card: a read failed when its driver was killed')
        check('test drivers', output, 'PASS: drivers test', 'case 18: device calls OK', 'case 18: device refused OK',
              'channel clients OK', 'channel calls OK', 'case 19: channel refused OK', 'program manager OK', 'driver swap OK', 'refused files OK', 'short replies OK', 'driver rollback: version 1003 exited 3 times, and version 11 is back', 'swaps by rights OK',
              'console: written through a swap ' + '0123456789' * 10, 'and none failed; the longest took',
              'console: written before its driver is killed', 'console: written while its driver restarts',
              'console: written after its driver restarted', 'console OK', 'video OK: ',
              'sd-card: a read failed when its driver was killed' if killed_reads else 'sd-card: a read outlived its driver, and was intact',
              'sd-card OK',
              *(['case 18: device interrupts OK', 'hw-rng OK', 'usb OK',
                 f'usb: {USB_DEVICES.get(usb, 0)} device(s) listed before and after its driver was swapped',
                 f'usb: {USB_DEVICES.get(usb, 0)} device(s) listed before and after its driver was killed',
                 *(['usb: a read failed when its driver was killed', 'usb: the next read returned what the device held']
                   if usb else [])]
                if machine == 'raspi3b'
                else ['hw-rng: no hardware RNG', 'usb: no USB controller here']))

        # driver swap -- the SD card's driver again, from its file on the card it serves; then names that are no driver's or
        # service's, or belong to the other kind.
        output = send_command('driver swap sd-card', timeout=30)
        check('driver swap', output, "Driver 'sd-card' swapped: version 7")
        output = send_command('driver swap nothing')
        check('driver swap', output, "There is no driver 'nothing'")
        output = send_command('driver swap network')
        check('driver swap', output, "'network' is a service: use `service swap network`")
        output = send_command('service swap wifi')
        check('service swap', output, "'wifi' is a driver: use `driver swap wifi`")
        listed = {kind: re.findall(r'^([a-z-]+) +(running|stopped|no device)', send_command(f'list {kind}'), re.MULTILINE) for kind in ('drivers', 'services')}
        on_this_board = 'running' if machine == 'raspi3b' else 'no device'

        # The system's own first, and then those found on the card, by name: test-boot started at boot, as its record asks.
        if listed == {'drivers': [('hw-rng', on_this_board), ('console', 'running'), ('video', 'running'), ('sd-card', 'running'), ('wifi', 'no device'),
                                  ('usb', on_this_board), ('test-boot', 'running'), ('test-echo', 'stopped'), ('test-nic', 'stopped')],
                      'services': [('filesystem', 'running'), ('network', 'running'), ('cli', 'running')]}:
            print('\nPASS [list drivers, list services]')
        else:
            print(f'\nFAIL [list drivers, list services]: {listed}')
            failures += 1

        # test load -- drivers copied to the card of the running system: bad files refused, each for its reason, and a good one
        # loaded, called, swapped and stopped.  Then what `driver load` says of one that it can't load.
        output = send_command('test load', timeout=60)
        check('test load', output, 'PASS: load test', 'or that take a channel or device, refused',
              'a driver copied to the card: loaded, called, swapped and stopped')
        check('driver load', send_command('driver load nothing'), "There is no file for a driver 'nothing' in /drivers")
        check('driver load', send_command('driver load sd-card'), "There is a driver or service 'sd-card' already")
        check('service load', send_command('service load nothing'), "There is no file for a service 'nothing' in /services")

        # list grants -- what the signed files of the running programs give them, by name and for all.
        output = send_command('list grants network')
        check('list grants', output, 'network (process ', 'memory   5120 KB', 'serve    network', 'channel  wifi rings restart-server')
        if 'filesystem' in output:
            print("\nFAIL [list grants]: another program's grants listed with the network service's")
            failures += 1
        output = send_command('list grants')
        check('list grants', output, 'sd-card (process ', 'serve    sd-card', 'filesystem (process ', 'channel  sd-card restart-server', 'system   console-input',
              'channel  filesystem restart-server read write path / system-files', 'serve    filesystem understands')
        output = send_command('list grants test-boot')
        check('list grants', output, 'test-boot (process ', 'run      at-boot', 'run      background', 'serve    test-boot')
        output = send_command('list grants nothing')
        check('list grants', output, "No driver or service 'nothing' is running")

        # test filesystem -- the EL0 filesystem service reads files forwards and backwards, lists directories, refuses bad
        # requests, and makes, writes, renames and deletes a file and a directory.  It is killed and swapped with files
        # open, and the SD card's driver is killed under a write.
        output = send_command('test filesystem', timeout=180)
        check('test filesystem', output, 'PASS: filesystem test', "volume 0 is 'RPI BOOT'", '/drivers/sd_card.drv: ',
              'HELLO.BIN among them', 'renamed.bin among them', "200000 bytes written in",
              "and intact after the SD card's driver and the service were killed", 'bad requests refused', '  32 files open at once, and one more refused',
              "after a restart an open file's handle is stale, and the file opens again",
              'files stayed open, and no read failed')

        # test bootfile -- what the kernel reads files with, as the service is killed under it.
        output = send_command('test bootfile', timeout=60)
        check('test bootfile', output, 'PASS: boot file test', "a kernel reader's ", ' bytes are the same across a restart')

        # The CLI's file commands, which are the service's clients.  They leave nothing behind.
        for command, *expected in (('create directory cli_test',), ('create directory cli_test', 'the name is in use'),
                                   ('create file cli_test/first.txt',), ('change directory cli_test',),
                                   ('rename file first.txt a_longer_name.txt',), ('list directory', 'for /cli_test', 'a_longer_name.txt'),
                                   ('delete file first.txt', "Unable to delete file 'first.txt': not found"),
                                   ('change filesystem "RPI BOOT"', "Filesystem changed to 'RPI BOOT'"),
                                   ('delete directory cli_test', 'the directory is not empty'),
                                   ('delete file cli_test/a_longer_name.txt',), ('rename directory cli_test cli_test_2',),
                                   ('delete directory cli_test_2',), ('list directory cli_test_2', 'not found')):
            output = send_command(command)
            if expected:
                check(command, output, *expected)
            elif 'Unable' in output or 'not found' in output:
                print(f'\nFAIL [{command}]: {output.strip()}')
                failures += 1

        # test scopes -- signed programs with a part of what a server offers: the test-echo driver is given its client's scopes, and sent
        # nothing while a version without `understands` serves; then some of the files, and one of the ports.
        output = send_command('test scopes', timeout=120)
        check('test scopes', output, 'PASS: scopes test',
              "a driver: given its client's scopes, and sent nothing while it did not know their attribute",
              "files: kept to its folders, by any name, and from the system's files", "network: kept to its port and the interfaces' status")

        # test netclient -- hello.bin as a client of the network service, which is swapped under it, and then with the test NIC's
        # rings itself, alone and while it serves a channel.  It leaves a new service, whose counters start with test net's.
        output = send_command('test netclient', timeout=120)
        check('test netclient', output, 'PASS: network client test',
              'a program: kept to its share, its stream echoed intact, and what two others left open was closed',
              "a program's connections were kept as the service was swapped twice", 'ring client: ', 'through a swap and a kill',
              'ring client that serves a channel: 200 calls answered between its frames')

        # test net -- the network service on the test NIC's rings: generated frames, the link following the driver, the driver killed mid-burst, and
        # two protocol violations, each caught and the driver restarted.  Then the service's IPv4 stack: a static
        # address another host has, refused, and one checked by ARP before use; ARP, pings out and in, an ICMP error,
        # a silent neighbour, a lost ARP request, malformed frames, the driver swapped under pings, a burst, TCP to
        # the peer's echo and discard services, and a driver restart while configured, which ends the TCP connection
        # open across it.  Then a DHCP lease after a lost DISCOVER, DNS lookups, cached and lost, UDP echoes, one of
        # them in fragments, port unreachable ending an exchange and a lookup, a renewal, a NAK and the release.  Then
        # IPv6, the test NIC its router: link-local and SLAAC addresses, pings both ways, DNS, UDP and TCP, a name's
        # IPv4 address tried once its IPv6 one refused, the peer's own address found taken, and DHCPv6, first for the
        # other configuration and then a lease, its renewal and release.
        output = send_command('test net', timeout=300)
        # Its blast sends as many datagrams as the machine manages in a second; the exact statistics below add them
        blast = re.search(r'blast: (\d+) datagrams in \d+ ms, the ring full (\d+) time', output)
        blast_datagrams, blast_full = (int(blast.group(1)), int(blast.group(2))) if blast else (0, 0)
        # So do its pings until the driver has been swapped
        swapped_under = re.search(r'swapped for \d+: (\d+) pings answered meanwhile', output)
        swap_pings = int(swapped_under.group(1)) if swapped_under else 0
        # Its IPv6 part prints what it added to the counters below, TCP's segments left out, as its timers make them vary
        ipv6_line = re.search(r'ipv6 counts:(.*)', output)
        v6 = {name: int(value) for name, value in re.findall(r'(\w+)=(\d+)', ipv6_line.group(1))} if ipv6_line else {}
        v6 = {name: v6.get(name, 0) for name in ('frames_sent', 'frames_received', 'ip_sent', 'ip_received', 'ip_dropped', 'udp_sent',
                                                 'udp_received', 'icmp_echo_replies', 'icmp_echoes_answered', 'dns_queries_sent',
                                                 'arp_requests_sent')}
        check('test net', output, 'PASS: net test', '10000 generated frames taken by the network service, which answered meanwhile',
              'link down and up as the driver says', 'pings answered meanwhile', 'killed mid-burst',
              'receive head out of range: caught', 'oversize slot: caught',
              "static address: the gateway's refused, another host answered its probe",
              'static address: probed by ARP before use, then announced', 'ping the gateway: 5 of 5 replied', 'ping off-link, through the gateway: 3 of 3 replied',
              'ping 192.0.2.1: host unreachable, from the gateway', 'ping a silent neighbour: 1 of 1 next hop did not answer',
              'ping after a lost ARP request: 1 of 1 replied', 'pinged by the test NIC: 10 of 10 answered',
              'malformed IP, ICMP and ARP: each counted and ignored', 'udp to a closed port: answered with port unreachable',
              'ping that drew a redirect: 1 of 1 replied', 'ping through the redirected gateway: 3 of 3 replied',
              'redirect: that host moved to the second gateway, another stayed',
              'ping burst: 200 of 200 replied', 'all reached the driver',
              'tcp: echoes of 1 to 4096 bytes came back intact, each connection closed',
              'tcp: 65536 bytes echoed through a stream, in order', 'all acknowledged',
              'tcp: a closed port refused the connection', 'tcp: a dropped segment was sent again, the echo intact',
              'tcp: data held by a zero window went when it opened', "tcp: the peer's RST ended the connection",
              'tcp: the restart ended the open connection, and a new one echoed',
              'link up again: the address checked by ARP before use', 'ping after a driver restart: 3 of 3 replied',
              'dhcp: 10.0.2.15/24 leased after a lost DISCOVER, gateway and DNS 10.0.2.2', 'dhcp: the address probed by ARP before use, then announced', 'ping over the lease: 3 of 3 replied',
              'nslookup peer.tnic: 10.0.2.2, then from the cache',
              'nslookup nowhere.tnic: not found; a lost query sent again; a bad name refused', 'ping peer.tnic: 3 of 3 replied',
              'udp echo: 20 of 20 datagrams back intact; a silent port timed out',
              'udp echo in two fragments, the last first: reassembled intact',
              'port unreachable: ended a udp exchange and a lookup at once', 'dhcp: the lease renewed, its address kept',
              'dhcp: a NAK at renewal lost the lease, and a new one followed', 'ping over the new lease: 3 of 3 replied',
              'dhcp: link up again, the lease confirmed by INIT-REBOOT, then its address checked',
              'ping after the link came back: 3 of 3 replied',
              'dhcp: the lease released on deconfiguring, its server found by ARP first',
              'ipv6: link-local and SLAAC addresses checked before use, router and DNS server advertised',
              'ping6 the peer: 3 of 3 replied', "ping6 the peer's link-local address: 3 of 3 replied",
              'ping6 off-link, through the router: 3 of 3 replied', 'ping6 2001:db8:ffff::1: address unreachable, from the router',
              'pinged over IPv6 by the test NIC, after it solicited the address: 10 of 10 answered',
              'nslookup peer.tnic over IPv6: 2001:db8:0:2::2', 'udp echo over IPv6: 5 of 5 datagrams back intact',
              'tcp over IPv6: echoes of 1 to 3000 bytes came back intact', 'tcp by name: refused over IPv6, then echoed over IPv4',
              "ipv6 static address: the peer's refused, found taken when checked",
              'dhcpv6: the other configuration asked for, and no address made',
              'dhcpv6: 2001:db8:0:2::15 leased once a router asked, checked before use', 'ping6 over the lease: 3 of 3 replied',
              'dhcpv6: the lease renewed, its address kept', 'dhcpv6: the lease released when IPv6 stopped', 'ipv6 counts:')

        # net and ping at the CLI, with the test NIC's driver stopped.
        output = send_command('net')
        check('net', output, 'tnic0: link down, MAC 02:54:4e:00:00:01, MTU 1500', 'not configured',
              f'icmp_echoes_answered     {10 + v6["icmp_echoes_answered"]}')
        # TCP's segments depend on timing, delayed ACKs and the blast, so the exact statistics below add these
        tcp_counts = {name: int(value) for name, value in re.findall(r'^\s*tcp_(sent|received)\s+(\d+)', output, re.MULTILINE)}
        tcp_sent, tcp_received = tcp_counts.get('sent', 0), tcp_counts.get('received', 0)
        if tcp_sent == 0 or tcp_received == 0:
            print('\nFAIL [net]: no TCP segments counted')
            failures += 1
        output = send_command('ping 10.0.2.2 1')
        check('ping', output, 'seq=1: no route', '10.0.2.2: 1 sent, 0 received')
        output = send_command('ping 10.0.2')
        check('ping', output, 'Usage: ping ADDRESS[%INTERFACE]|NAME [COUNT]')
        output = send_command('ping fe80::1%wlan9 1')
        check('ping', output, 'Usage: ping ADDRESS[%INTERFACE]|NAME [COUNT]')
        output = send_command('ping 2001:db8::1 1')
        check('ping', output, 'seq=1: no route', '2001:db8::1: 1 sent, 0 received')
        output = send_command('ping nowhere.tnic 1')
        check('ping', output, 'ping: nowhere.tnic: no DNS server')
        output = send_command('nslookup nowhere.tnic')
        check('nslookup', output, 'nowhere.tnic: no DNS server')
        output = send_command('nslookup bad..name')
        check('nslookup', output, 'bad..name: bad name')
        output = send_command('net tcp 10.0.2.2 7 hello')
        check('net tcp', output, '10.0.2.2 port 7: no route')
        output = send_command('net tcp 10.0.2.2 hello')
        check('net tcp', output, 'Usage: net tcp ADDRESS[%INTERFACE]|NAME PORT TEXT')
        output = send_command('net tcpblast 10.0.2.2 9 1')
        check('net tcpblast', output, '10.0.2.2 port 9: 1 s of TCP', '10.0.2.2 port 9: no route')
        output = send_command('net tcpsink 9000 1')
        check('net tcpsink', output, 'port 9000: listening for 1 s', '0 connection(s), 0 bytes')
        output = send_command('net tcpsink')
        check('net tcpsink', output, 'Usage: net tcpsink PORT [SECONDS]')
        output = send_command('net dhcp wlan9')
        check('net dhcp', output, 'wlan9: no such interface')
        output = send_command('net dhcp tnic0')
        check('net dhcp', output, 'tnic0: DHCP started')
        output = send_command('net')
        check('net', output, 'dhcp selecting, 1 discover(s) sent')
        output = send_command('net down tnic0')
        check('net down', output, 'tnic0: deconfigured')
        output = send_command('net up tnic0 10.0.2.255/24')
        check('net up', output, 'tnic0: bad address')
        output = send_command('net up wlan9 10.0.2.15/24')
        check('net up', output, 'wlan9: no such interface')
        output = send_command('net up tnic0 10.0.2.15/24 10.0.2.2 10.0.2.3')
        check('net up', output, 'tnic0: configured')
        output = send_command('net')
        check('net', output, 'address being checked with ARP')
        output = send_command('net down tnic0')
        check('net down', output, 'tnic0: deconfigured')
        output = send_command('net down tnic0')
        check('net down', output, 'tnic0: not configured')
        # `net ipv6`: here only what is refused before anything is sent
        output = send_command('net ipv6')
        check('net ipv6', output, 'Usage: net ipv6 INTERFACE [ADDRESS/PREFIX [GATEWAY]] [dns ADDRESS] | net ipv6 INTERFACE off')
        output = send_command('net ipv6 wlan9')
        check('net ipv6', output, 'wlan9: no such interface')
        output = send_command('net ipv6 tnic0 2001:db8::50/64 2001:db9::1')
        check('net ipv6', output, 'tnic0: bad gateway')
        output = send_command('net ipv6 tnic0 off')
        check('net ipv6', output, 'tnic0: not configured')
        # A static IPv6 address on the link that is down: shown, and checked only once it comes up, so nothing is sent
        output = send_command('net ipv6 tnic0 2001:db8::50/64 fe80::1 dns 2001:db8::53')
        check('net ipv6', output, 'tnic0: IPv6 started, checking its addresses')
        output = send_command('net')
        check('net', output, 'ipv6 checking, DNS 2001:db8::53', 'inet6 2001:db8::50/64, static, being checked, valid never',
              '/64, link-local, being checked, valid never', 'router fe80::1, expires never')
        output = send_command('net ipv6 tnic0 off')
        check('net ipv6', output, 'tnic0: IPv6 off')
        output = send_command('net down tnic0')
        check('net down', output, 'tnic0: not configured')

        # wifi: QEMU has no chip, and on raspi4b the chip's controller holds the SD card.
        output = send_command('wifi status')
        check('wifi', output, 'wifi: no WiFi chip here')
        output = send_command('wifi start GB')
        check('wifi', output, 'wifi: no WiFi chip here')
        output = send_command('wifi scan')
        check('wifi', output, 'wifi: no WiFi chip here')
        output = send_command('wifi join "some network" "a passphrase"')
        check('wifi', output, 'wifi: no WiFi chip here')
        output = send_command('wifi leave')
        check('wifi', output, 'wifi: no WiFi chip here')
        output = send_command('test wifi')
        check('test wifi', output, 'test wifi: no WiFi chip here')
        output = send_command('test wifi 192.168.0.500')
        check('test wifi', output, "'192.168.0.500' is not an address, or a name to look up")
        output = send_command('net dhcp wlan0')
        check('wifi', output, 'wlan0: no such interface')

        # usb: the Pi 3's DWC2 driver serves the channel with no devices yet; the Pi 4 and Pi 5 have no controller.
        output = send_command('usb list')
        if machine == 'raspi3b' and usb == 'direct':
            check('usb', output, USB_STICK_DIRECT)
        elif machine == 'raspi3b' and usb == 'hub':
            check('usb', output, USB_HUB, USB_STICK_BEHIND_HUB)
        elif machine == 'raspi3b':
            check('usb', output, 'usb: no devices')
        else:
            check('usb', output, 'usb: no USB controller here')

        # usb mass storage: the 16 MB stick, written and read back -- 32 blocks is the most one call moves, 16 KB, and
        # behind the full-speed hub it takes eight channel transfers each way.  The stick starts zeroed.
        if machine == 'raspi3b' and usb:
            output = send_command('usb capacity')
            check('usb storage', output, 'usb: capacity 32768 blocks of 512 bytes (16 MB)')
            output = send_command('usb read 100 32')
            check('usb storage', output, 'usb: read 32 block(s) at lba 100, every byte 00')
            output = send_command('usb write 100 32 a5')
            check('usb storage', output, 'usb: wrote 32 block(s) at lba 100, every byte a5')
            output = send_command('usb read 100 32')
            check('usb storage', output, 'usb: read 32 block(s) at lba 100, every byte a5')
            output = send_command('usb write 32767 1 5a')
            check('usb storage', output, 'usb: wrote 1 block(s) at lba 32767, every byte 5a')
            output = send_command('usb read 32767 1')
            check('usb storage', output, 'usb: read 1 block(s) at lba 32767, every byte 5a')
            output = send_command('usb read 99 2')
            check('usb storage', output, 'usb: read 2 block(s) at lba 99, bytes differ: 00 at 0, a5 at 512')
            output = send_command('usb read 32767 2')
            check('usb storage', output, "usb: the blocks are past the device's end or more than one transfer holds")
        elif machine != 'raspi3b':
            output = send_command('usb capacity')
            check('usb storage', output, 'usb: no USB controller here')

        # `net trace`: the interface's frames, captured from now; none while its link is down
        output = send_command('net trace')
        check('net trace', output, 'Usage: net trace INTERFACE [show]')
        output = send_command('net trace wlan0')
        check('net trace', output, 'wlan0: no such interface')
        output = send_command('net trace tnic0')
        check('net trace', output, 'tnic0: tracing ARP, unicast IPv4 and IPv6 frames both ways')
        child.sendline('net trace tnic0 show')
        child.expect(r'tnic0: \d+ frame\(s\) traced', timeout=TIMEOUT)
        child.expect(PROMPT, timeout=TIMEOUT)
        print('\nPASS [net trace]: found "tnic0: N frame(s) traced"')

        # `net blast` and `net rate`, for throughput: here only their refusals, since tnic0 has no driver outside `test net`
        output = send_command('net blast')
        check('net blast', output, 'Usage: net blast ADDRESS[%INTERFACE] [SECONDS]')
        output = send_command('net blast 10.0.2.2 1')
        check('net blast', output, '10.0.2.2: no route')
        output = send_command('net rate tnic0 1')
        check('net rate', output, 'tnic0: received 0 frames, 0.00 Mbit/s; sent 0 frames, 0.00 Mbit/s')

        # The WiFi firmware, when `make wifi-firmware` has put it on the image: the boot partition's /firmware, which the
        # kernel loads it from on a Pi 4 or Pi 5, lists with its long names.  `hypervisor update` opens a file the way
        # the WiFi task does (BootFile), so the NVRAM, which is no hypervisor, is found and
        # rejected, and the running hypervisor stays as it was.
        if os.path.exists(os.path.join(os.path.dirname(kernel), 'firmware', 'brcmfmac43455-sdio.bin')):
            output = send_command('list directory firmware')
            check('wifi firmware', output, 'brcmfmac43455-sdio', '548728')
            output = send_command('hypervisor update /firmware/brcmfmac43455-sdio.txt')
            check('wifi firmware', output, 'Hypervisor update failed: image rejected')

        # hypervisor update — live update.  Failures first, each leaving v0.1 running.  Then the v0.2 build on the SD image
        # replaces it on every core without a reboot, and every test after this runs on the updated hypervisor.
        output = send_command('hypervisor update /nonexistent.bin')
        check('hypervisor update, missing file', output, 'Hypervisor update failed: file not found')
        output = send_command('hypervisor update /hello.bin')
        check('hypervisor update, not a hypervisor', output, 'Hypervisor update failed: image rejected')
        output = send_command('hypervisor update /hypervisor_unsigned.bin')
        check('hypervisor update, unsigned', output, 'Hypervisor update failed: not signed by a key the running hypervisor trusts')
        output = send_command('hypervisor version')
        check('hypervisor version after failed updates', output, f'Hypervisor v0.1 (ABI {ABI})')

        output = send_command('hypervisor update /hypervisor_v0_2.bin')
        check('hypervisor update', output, 'HYP: live update from v0.1 to v0.2', f'Hypervisor updated: now v0.2 (ABI {ABI})')
        output = send_command('hypervisor version')
        check('hypervisor version after update', output, f'Hypervisor v0.2 (ABI {ABI})')
        output = send_command('test hypervisor')
        check('test hypervisor after update', output, 'PASS: hypervisor test', long_line)
        check_stage2('test stage2 after update')

        # test memory — allocator correctness + the "did we actually unlock
        # the real amount of RAM" regression guard
        output = send_command('test memory')
        check('test memory', output, 'PASS: memory allocator correctness test')

        # test memorysoak — short duration here; this is a regression smoke
        # check that the churn path itself works, not a real soak run. Extra
        # pexpect timeout headroom for QEMU being slower than real hardware,
        # on top of the 10s of in-OS wall-clock time the test itself requests.
        output = send_command('test memorysoak --seconds=10', timeout=90)
        check('test memorysoak', output, 'PASS: memory soak test')

        # test usertask — verifies user-space task execution, fault handling,
        # and heap isolation across different argument scenarios. Exercises the
        # complete user-task lifecycle from EL1 fork to EL0 execution and back.
        output = send_command('test usertask', timeout=240)
        check('test usertask', output, 'PASS: user task test')

        # "hello from EL0" also appears inside case 0's own "[expect: ... 'hello from EL0']"
        # label, so a plain substring test passes even when case 0 never ran.  Require it as
        # a whole line, which only the task itself produces.
        if re.search(r'^hello from EL0\s*$', output, re.M):
            print('\nPASS [test usertask]: found line "hello from EL0"')
        else:
            print('\nFAIL [test usertask]: line "hello from EL0" not found in output')
            failures += 1

        # Cases 1-3 are SUPPOSED to be killed, so the real pass condition is the ABSENCE of
        # the "NOT KILLED" line hello.c prints when an expected fault did not happen. The
        # kernel counts forks, not arrivals, which is what let this command report PASS on a
        # run where a case-4 task never reached EL0.

        # Case 4 runs two tasks at once and the console has no lock, so their two lines can
        # come out interleaved character by character.  Accept any such shuffle of exactly
        # two "case 4: isolated" lines; ALIASED, MALLOC FAILED or a missing task are not.

        if not case4_result_ok(output):
            print('\nFAIL [test usertask]: case 4 did not report "isolated" from both tasks')
            failures += 1

        # Case 12: statistics a user program defines are registered at load, read by the kernel
        # through its own mapping, written back to the process, and removed and freed once the
        # task is reaped.  The process prints TIMED OUT if it never sees the kernel's write.
        check('test usertask', output,
              'case 12: statistics set',
              'user statistics read through the kernel mapping',
              'case 12: kernel write seen',
              'user statistics removed and freed after the task was reaped')

        # Case 13: a second process, run while case 12 waits, uses the statistics system calls.
        # It reads its own statistics, sees neither the other process nor any of its statistics, as
        # it isn't signed, and has kernel pointers refused.
        # Any failure prints "case 13: FAIL".
        check('test usertask', output,
              'case 13: own statistic readable',
              'case 13: other processes hidden',
              'case 13: other process statistics hidden',
              'case 13: bad arguments refused')

        if 'case 13: FAIL' in output:
            print('\nFAIL [test usertask]: case 13 reported a failure')
            failures += 1

        # Case 14: an ordinary process, not a service.  Its statistics are writable private data,
        # and none of them is registered, so the system calls do not find them.
        check('test usertask', output, 'case 14: statistics private to an ordinary process')

        # Cases 24 and 25: a process's start information is right, read-only and has random numbers of its own.
        check('test usertask', output, 'case 24: start information OK', 'start information: each process got its own random numbers')

        if 'case 14: FAIL' in output:
            print('\nFAIL [test usertask]: case 14 reported a failure')
            failures += 1

        # Case 21: the clone system call, kernel tasks only, refused to a process.
        check('test usertask', output, 'case 21: clone refused OK')

        # Case 28: the console's input, a halt and a kernel command, refused to a program without the rights.
        check('test usertask', output, 'case 28: management refused OK')

        # Case 30: an unsigned program gets only the safe calls and 16 MB of heap, and can't write control characters.
        check('test usertask', output, 'case 30: [2Jcontrol characters dropped', 'case 30: only the safe calls OK')

        # The demand-paging cases must report OK in every pass.
        # Cases 8 and 9 (wild heap pointer, guard gap) are caught by the 'NOT KILLED' scan below.
        for good in ('case 7: demand paging OK',
                     'case 10: deep stack OK',
                     'case 11: kernel first touch OK'):
            if good not in output:
                print(f'\nFAIL [test usertask]: missing "{good}"')
                failures += 1

        # Eleven cases are SUPPOSED to be killed (args 1, 2, 3, 4, 6, 8, 9, 22, 25, 29, 31).  Each announces
        # itself just before the faulting access and prints "NOT KILLED" if it survives, so
        # require every announcement exactly once; the 'NOT KILLED' scan below then proves each
        # one died, and the kernel's "task killed" line must name each.
        # A positive case dying early is caught by the "OK" lines above, 'hello from EL0', and
        # the case 4 check.
        for announced in ('case 1: reading the kernel linear map',
                          'case 1b: reading 0x80000',
                          'case 2: writing to user text',
                          'case 3: executing from the stack',
                          'case 5: invalid syscall',
                          'case 8: writing above the heap break',
                          'case 9: writing into the guard gap',
                          'case 22: calling a kernel function',
                          'case 25: writing the start information',
                          'case 29: reading a debug register',
                          'case 31: last page of the stack OK, writing below it'):
            if output.count(announced) != 1:
                print(f'\nFAIL [test usertask]: expected exactly one "{announced}"')
                failures += 1

        killed = len(re.findall(r'ERROR .*Exception in User Task - task killed: \S+', output))
        if killed != 11:
            print(f'\nFAIL [test usertask]: expected 11 "task killed" errors, got {killed}')
            failures += 1

        check('test usertask', output, 'HYP TRAP core=', ' el=0 esr=0x62')

        for bad in ('Failed to move task to user space', 'NOT KILLED', 'FAILED'):
            if bad in output:
                print(f'\nFAIL [test usertask]: unexpected "{bad}" in output')
                failures += 1

        # test sleep — kernel and user tasks block until a deadline instead of spinning: no sleep
        # ends early or more than the scheduler-tick bound late, and a sleeping task is not scheduled.
        output = send_command('test sleep', timeout=60)
        check('test sleep', output, 'PASS: sleep test', 'case 15: sleep OK')

        # test wait / test mutex — the wait queue and the blocking mutex across every core: each
        # posted token taken exactly once, mutual exclusion, and a waiter that a re-locking hog
        # cannot starve.
        output = send_command('test wait', timeout=60)
        check('test wait', output, 'PASS: wait test')

        output = send_command('test mutex', timeout=60)
        check('test mutex', output, 'PASS: mutex test')

        # list statistics — the kernel counts every user task a fault killed: the eleven test usertask cases
        # above, the case 16 task each of the two test stage2 runs kills, and the three crashes of the test-echo
        # driver in test drivers.
        expected_user_faults = 11 + 2 + 3
        output = send_command('list statistics')
        check('list statistics', output, 'Statistics:', 'tasks.user_faults')

        faults = re.search(r'^\s*0\s+1\s+counter\s+tasks\.user_faults\s+(\d+)\s*$', output, re.MULTILINE)
        if faults is None or int(faults.group(1)) != expected_user_faults:
            print(f'\nFAIL [list statistics]: expected tasks.user_faults to be {expected_user_faults}, got '
                  f'{faults.group(1) if faults else "no tasks.user_faults line"}')
            failures += 1
        else:
            print(f'\nPASS [list statistics]: tasks.user_faults is {expected_user_faults}')

        # The program manager started the test-echo driver once and restarted it after two crashes and a kill, and
        # killed it again to stop it; then started it once more, restarted it after a crash and killed it to stop it.
        # The swap test started the driver, 13 processes to replace it, one of them let down by a test flag and
        # restarted, and one more it was stopped in the middle of: 16 starts, 1 restart, 15 kills.  On raspi3b the
        # hw-rng driver was swapped once too.
        # The refused files test started it from two bad files, a missing one and its own, swapped it to a bad one and
        # killed it to stop it: 5 starts, 1 kill, and no restart, as a refused driver stays down.
        # It started the console and sd-card drivers at boot and restarted each after test
        # drivers killed it.  It started the video driver at boot too, and again after test drivers killed it to stop it.  On raspi3b the same goes for the hw-rng and usb drivers.
        # The rollback test started it, had a swap refused after the new process started, swapped it and stopped it, and
        # restarted it after 3 exits: 6 starts, 3 restarts, 3 kills.
        # The swap rights test started it twice, asked for 4 swaps, of which 2 were refused once the new process had started, and
        # stopped it twice: 6 starts, 6 kills.
        # The filesystem service started at boot, test filesystem killed it twice to restart it and swapped it twice, and killed
        # the sd-card driver once, and test bootfile killed the service once: 7 starts, 4 restarts, 6 kills.
        # The console, video and test NIC drivers, and raspi3b's usb driver, were swapped once each, and the sd-card driver
        # twice, once by `driver swap`: a start and a kill each.
        # test drivers also killed a channel client in a call.
        # test scopes started the test-echo driver, swapped it twice and stopped it: 3 starts, 3 kills.
        # test netclient started the test NIC driver, swapped it and restarted it after a kill, then stopped it.  test net
        # started it again and restarted it five times, each after a kill, twice for a protocol error, and stopped it:
        # 9 starts, 6 restarts, 9 kills, besides the swap counted above.
        # The network service started at boot, and test netclient swapped it twice, stopped it and started it again: 4 starts, 3 kills.
        # The command line started at boot, and so did the test-boot driver.
        # test load started the test-late driver, swapped it and stopped it: 2 starts, 2 kills.
        hw_rng = 1 if machine == 'raspi3b' else 0
        usb_driver = 1 if machine == 'raspi3b' else 0
        swapped = 5 + usb_driver
        for stat_id, name, expected in ((48, 'programs.starts', 12 + 16 + 6 + 6 + 3 * hw_rng + 7 + 2 * usb_driver + swapped + 5 + 3 + 9 + 4 + 1 + 1 + 2),
                                        (49, 'programs.restarts', 6 + 1 + hw_rng + 6 + usb_driver + 3 + 4),
                                        (50, 'tasks.kills', 7 + 15 + 1 + 6 + 2 * hw_rng + 7 + usb_driver + swapped + 3 + 3 + 7 + 4 + 2)):
            found = re.search(rf'^\s*0\s+{stat_id}\s+counter\s+{re.escape(name)}\s+(\d+)\s*$', output, re.MULTILINE)
            if found is None or int(found.group(1)) != expected:
                print(f'\nFAIL [list statistics]: expected {name} to be {expected}, got '
                      f'{found.group(1) if found else "no " + name + " line"}')
                failures += 1
            else:
                print(f'\nPASS [list statistics]: {name} is {expected}')

        # The memory metrics are maintained by the page allocator itself.  free_pages is a running
        # gauge, so it must be a plausible nonzero count; invalid_releases and last_invalid_release
        # are correctness canaries that must stay zero -- a nonzero value means a double free or a
        # stray pointer freed a page the kernel did not own.  (The console wraps the 82-column
        # listing lines, so the value lands on the line after the name; \s+ spans that.)
        def stat_value(stat_id: int, kind: str, name: str, process: str = '0') -> int | None:
            m = re.search(rf'^\s*{process}\s+{stat_id}\s+{kind}\s+{re.escape(name)}\s+(\d+)\s*$',
                          output, re.MULTILINE)
            return int(m.group(1)) if m else None

        free_pages = stat_value(2, 'gauge', 'memory.free_pages')
        if free_pages is None or free_pages <= 0:
            print(f'\nFAIL [list statistics]: expected memory.free_pages > 0, got {free_pages}')
            failures += 1
        else:
            print(f'\nPASS [list statistics]: memory.free_pages is {free_pages}')

        invalid_releases = stat_value(3, 'counter', 'memory.invalid_releases')
        if invalid_releases != 0:
            print(f'\nFAIL [list statistics]: expected memory.invalid_releases to be 0, got {invalid_releases}')
            failures += 1
        else:
            print('\nPASS [list statistics]: memory.invalid_releases is 0')

        if stat_value(4, 'counter', 'memory.alloc_failures') is None:
            print('\nFAIL [list statistics]: memory.alloc_failures line missing')
            failures += 1
        else:
            print('\nPASS [list statistics]: memory.alloc_failures present')

        last_invalid_release = stat_value(5, 'timestamp', 'memory.last_invalid_release')
        if last_invalid_release != 0:
            print(f'\nFAIL [list statistics]: expected memory.last_invalid_release to be 0 (never), got {last_invalid_release}')
            failures += 1
        else:
            print('\nPASS [list statistics]: memory.last_invalid_release is 0 (never)')

        # The scheduling metrics are maintained in the scheduler itself.  By now every one must
        # have moved: the run exercised voluntary yields, timer-tick preemption, and dozens of
        # short-lived user tasks.  running counts the cores whose current task is RUNNING -- it
        # can briefly dip below the core count while a zombie spins awaiting its next switch,
        # but it can never exceed it.  Each core's run list keeps its idle task forever, so its
        # depth never reaches zero.  dropped_zombies is a correctness canary that must stay zero
        # -- a nonzero value means a zombie leaked its stack and address space.
        def expect_stat(stat_id: int, kind: str, name: str, ok, describe: str, process: str = '0') -> None:
            nonlocal failures
            value = stat_value(stat_id, kind, name, process)
            if value is None or not ok(value):
                print(f'\nFAIL [list statistics]: {name} {describe}, got {value}')
                failures += 1
            else:
                print(f'\nPASS [list statistics]: {name} {describe} ({value})')

        expect_stat(6, 'counter', 'tasks.voluntary_switches', lambda v: v > 0, '> 0')
        expect_stat(7, 'counter', 'tasks.preemptive_switches', lambda v: v > 0, '> 0')
        expect_stat(8, 'counter', 'tasks.timeslices_granted', lambda v: v > 0, '> 0')
        expect_stat(9, 'gauge', 'tasks.running', lambda v: 1 <= v <= 4, 'in 1..4')
        expect_stat(10, 'gauge', 'tasks.zombies', lambda v: v > 0, '> 0')
        expect_stat(11, 'counter', 'tasks.dropped_zombies', lambda v: v == 0, '== 0')
        # One line per core: each run list always holds its idle task, and the emulated boards have four cores.
        for core in range(4):
            expect_stat(12, 'array', f'tasks.runlist_depth[{core}]', lambda v: v >= 1, '>= 1')
        if stat_value(12, 'array', 'tasks.runlist_depth[4]') is not None:
            print('\nFAIL [list statistics]: tasks.runlist_depth has an element past the last core')
            failures += 1
        else:
            print('\nPASS [list statistics]: tasks.runlist_depth has one element per core')
        expect_stat(16, 'counter', 'scheduler.missed_interrupts', lambda v: v >= 0, 'present')

        # The wait metrics.  test sleep, test wait, test mutex and the reaper block, and every sleep
        # ends by its timeout.
        # Nothing waits for storage I/O yet, so waiting_io must stay zero.
        expect_stat(34, 'gauge', 'tasks.waiting', lambda v: v >= 0, '>= 0')
        expect_stat(35, 'gauge', 'tasks.waiting_io', lambda v: v == 0, '== 0')
        expect_stat(36, 'counter', 'tasks.blocks', lambda v: v > 0, '> 0')
        expect_stat(37, 'counter', 'tasks.wakeups', lambda v: v >= 0, 'present')
        expect_stat(38, 'counter', 'tasks.wait_timeouts', lambda v: v > 0, '> 0')
        expect_stat(39, 'counter', 'mutex.handoffs', lambda v: v >= 0, 'present')
        expect_stat(40, 'counter', 'scheduler.deadline_interrupts', lambda v: v > 0, '> 0')

        # The address-space metrics.  demand_page_faults must have moved -- test usertask
        # demand-pages heap and stack pages in several cases.  demand_page_failures is a
        # correctness canary that must stay zero: a nonzero value means a page-in lost a
        # frame or table allocation.  address_spaces is racy in the instant sense (a zombie
        # keeps its space for the reaper's one-second grace), but it must never accumulate:
        # a space not returned once its task is gone is an ASID leak, which no page count
        # would show.  The limit is the raspi3b's 8 drivers and services, and 2 zombies.
        expect_stat(17, 'gauge', 'mmu.address_spaces', lambda v: v <= 10, '<= 10')
        expect_stat(18, 'counter', 'mmu.demand_page_faults', lambda v: v > 0, '> 0')
        expect_stat(19, 'counter', 'mmu.demand_page_failures', lambda v: v == 0, '== 0')

        # The SD card metrics are the driver's own, since its process started: test filesystem was the last to kill it, and
        # wrote the card after that.  io_failures and last_io_failure are correctness canaries: any failure means a request
        # gave up after all its retries; transfer_aborts means a data command hit an error at all.
        sd_card = r'[1-9]\d*'
        expect_stat(1, 'counter', 'emmc.reads', lambda v: v > 0, '> 0', sd_card)
        expect_stat(2, 'counter', 'emmc.writes', lambda v: v > 0, '> 0', sd_card)
        expect_stat(3, 'counter', 'emmc.blocks_read', lambda v: v >= stat_value(1, 'counter', 'emmc.reads', sd_card), '>= reads', sd_card)
        expect_stat(4, 'counter', 'emmc.blocks_written', lambda v: v >= stat_value(2, 'counter', 'emmc.writes', sd_card), '>= writes', sd_card)
        expect_stat(5, 'counter', 'emmc.io_failures', lambda v: v == 0, '== 0', sd_card)
        expect_stat(6, 'timestamp', 'emmc.last_io_failure', lambda v: v == 0, 'never set', sd_card)
        expect_stat(7, 'counter', 'emmc.command_retries', lambda v: v >= 0, 'present', sd_card)
        expect_stat(8, 'counter', 'emmc.io_time_us', lambda v: v > 0, '> 0', sd_card)
        expect_stat(9, 'gauge', 'emmc.max_io_time_us', lambda v: 0 < v <= stat_value(8, 'counter', 'emmc.io_time_us', sd_card), 'in 1..io_time_us', sd_card)
        expect_stat(10, 'counter', 'emmc.card_resets', lambda v: v == 1, '== 1', sd_card)
        expect_stat(11, 'counter', 'emmc.transfer_aborts', lambda v: v == 0, '== 0', sd_card)
        # High speed unless the command line keeps the card at default speed
        khz = 25000 if 'sd_speed=default' in extra_cmdline else 50000
        expect_stat(12, 'gauge', 'emmc.bus_clock_khz', lambda v: v == khz, f'== {khz}', sd_card)

        # The network service's own counters, since test netclient started it: that test's own frames aren't among them.  It
        # received 10,000 generated frames and at least 500 of the killed burst.  Over the static configuration the stack
        # sent 226 IPv4 datagrams (216 pings and 10 answers), 7 ARP requests (two for the gateway, the second once the
        # link came back up and emptied the cache, three for the silent neighbour, two around the lost one) and one ARP
        # reply, and dropped 7 of the malformed datagrams at the IP layer.
        # Its address was checked three times, 3 ARP probes then 2 announcements each (bound twice, and again when the
        # restarted driver brought the link up), after one probe for the gateway's address that the gateway answered.
        #
        # Over DHCP it sent 46 datagrams and took 42, and sent 3 ARP requests, one after each lease and one once the link
        # came back, and before using each leased address 3 ARP probes, then 2 announcements once it was:
        #     lease       2 DISCOVERs (the first lost) and a REQUEST out; OFFER and ACK in
        #     pings       3 + 3 by name + 3 after the NAK + 3 after the link came back, each answered
        #     DNS         4 queries (peer.tnic, nowhere.tnic, lost.tnic twice) and 3 responses; the rest cached
        #     UDP         21 datagrams out, 20 echoed
        #     renewal     REQUEST and ACK; then REQUEST and NAK, a DISCOVER, OFFER, REQUEST and ACK
        #     reboot      the driver restarted: an INIT-REBOOT REQUEST and ACK, the address checked again
        #     release     the link bounced, emptying the ARP cache: another INIT-REBOOT REQUEST and ACK and address check,
        #                 then one ARP request for the server, and the RELEASE
        # So 35 UDP datagrams out (10 DHCP, 4 DNS, 21 echo) and 31 in (8 DHCP, 3 DNS, 20 echo), two leases, and 12 more
        # echo replies.  `net dhcp` at the CLI adds one DISCOVER, counted though the link is down.
        #
        # Five more exchanges cover ICMP errors and fragments:
        #     hostile     the unknown protocol answered with protocol unreachable: 1 out
        #     closed port a datagram in, port unreachable out
        #     fragments   a UDP echo out, its reply in as 2 fragments
        #     refused     a UDP echo and a DNS query out, each answered with port unreachable
        # So 5 more IPv4 datagrams each way, 3 more UDP datagrams out and 2 in, and one more DNS query.
        #
        # A redirect then sends 5 more pings, all answered, one more ARP request for the second gateway, and takes the
        # redirect itself: 6 frames out, 5 IPv4 datagrams out and 6 in.
        #
        # The blast pings the peer once, answered, then sends N datagrams the ring took; the K it found full count as
        # UDP sent but never reach the IP count or the ring.  Each TCP segment is one frame and one IP datagram.
        #
        # The pings while the driver was swapped, 'swap_pings', were all answered.
        #
        # The IPv6 part adds what it printed, 'v6'.
        def expect_net_stat(stat_id: int, name: str, ok, describe: str) -> None:
            expect_stat(stat_id, 'counter', f'net.{name}', ok, describe, r'[1-9]\d*')

        blast_sent = blast_datagrams + 1
        frames_sent = 332 + swap_pings + blast_sent + tcp_sent + v6['frames_sent']
        expect_net_stat(1, 'frames_sent', lambda v: v == frames_sent, f'== {frames_sent}')
        expect_net_stat(2, 'frames_received', lambda v: v >= 10718 + v6['frames_received'], f">= {10718 + v6['frames_received']}")
        expect_net_stat(3, 'transmit_drops', lambda v: v >= blast_full, f'>= {blast_full}')
        expect_net_stat(4, 'protocol_errors', lambda v: v == 2, '== 2')
        ip_received = 289 + swap_pings + tcp_received + v6['ip_received']
        expect_net_stat(5, 'ip_received', lambda v: v == ip_received, f'== {ip_received}')
        ip_sent = 283 + swap_pings + blast_sent + tcp_sent + v6['ip_sent']
        expect_net_stat(6, 'ip_sent', lambda v: v == ip_sent, f'== {ip_sent}')
        expect_net_stat(7, 'ip_dropped', lambda v: v == 7 + v6['ip_dropped'], f"== {7 + v6['ip_dropped']}")
        expect_net_stat(8, 'arp_requests_sent', lambda v: v == 12 + v6['arp_requests_sent'], f"== {12 + v6['arp_requests_sent']}")
        expect_net_stat(9, 'arp_failures', lambda v: v == 1, '== 1')
        expect_net_stat(10, 'icmp_echoes_answered', lambda v: v == 10 + v6['icmp_echoes_answered'], f"== {10 + v6['icmp_echoes_answered']}")
        expect_net_stat(11, 'icmp_echo_replies', lambda v: v == 233 + swap_pings + v6['icmp_echo_replies'], f"== {233 + swap_pings + v6['icmp_echo_replies']}")
        udp_sent = 39 + blast_datagrams + blast_full + v6['udp_sent']
        expect_net_stat(12, 'udp_sent', lambda v: v == udp_sent, f'== {udp_sent}')
        expect_net_stat(13, 'udp_received', lambda v: v == 33 + v6['udp_received'], f"== {33 + v6['udp_received']}")
        expect_net_stat(14, 'dhcp_leases', lambda v: v == 2, '== 2')
        expect_net_stat(15, 'dns_queries_sent', lambda v: v == 5 + v6['dns_queries_sent'], f"== {5 + v6['dns_queries_sent']}")

        # test addrspace — checks the address space / page table layer, including
        # that the syscall boundary range-checks before it walks.
        output = send_command('test addrspace')
        check('test addrspace', output, 'PASS: address space test', 'a page unmapped: refused by the MMU', 'loaded statistics: 4 registered')

        # test fpsimd -- each task's FP/SIMD registers, across switches and syscalls, with kernel sections on every core.
        # After the exact statistics above, as its tasks would change them.
        output = send_command('test fpsimd', timeout=120)
        check('test fpsimd', output, 'PASS: fpsimd test', 'FP and SIMD arithmetic and float formatting work',
              'kept their registers across preemption', 'started clean and kept their registers')

        # test signature -- the SHA-512 and Ed25519 code signed images rely on, built as EL2 and EL3 will build it.
        output = send_command('test signature', timeout=60)
        check('test signature', output, 'PASS: signature test', '20 of 20 valid signatures accepted')

        # test rights -- what a signed program with the right to inspect sees of others, which the unsigned hello.bin doesn't.
        output = send_command('test rights', timeout=30)
        check('test rights', output, 'PASS: rights test', 'public statistic read', "signed program's stack OK")

        # test wxn -- on every core, writes to kernel code and read-only data fault, and so do calls into kernel data.
        output = send_command('test wxn', timeout=30)
        # Then the kernel's own tables are changed to allow them, and stage-2 refuses, but for a call into other memory: no
        # core here has FEAT_XNX.
        check('test wxn', output, 'PASS: wxn test', 'and data refused calls, on 4 cores', "nor could it with its page tables changed",
              "can't keep EL1 from running other code", 'reason=read-only', 'reason=no-execute')

        # test netservice -- the network service at EL0, a TCP/IP stack on the test NIC's rings: its sockets, then the NIC's driver killed and breaking the ring protocol under it, and the service killed and
        # swapped: without its state, and with it, under open connections.  Also after the exact statistics.
        output = send_command('test netservice', timeout=240)
        check('test netservice', output, 'PASS: network service test', 'ping the gateway: 5 of 5 replied', 'udp echo: 20 datagrams back intact',
              'udp blast:', 'tcp stream: 65536 bytes echoed, in order', 'tcp blast:', 'all acknowledged',
              'a closed port refused the connection; bad requests refused', 'lookup: peer.tnic is 10.0.2.2',
              'dhcp: 10.0.2.15 leased', "ipv6: an address made from the router's prefix", 'ping6 the peer: 5 of 5 replied',
              'tcp over IPv6: 65536 bytes echoed, in order', 'reports: a lease from 10.0.2.2, ',
              "trace: a ping's frame, as the service describes it", 'ping after the NIC driver was killed: 5 of 5 replied',
              'ping after the NIC driver broke the ring protocol: 5 of 5 replied',
              'the NIC driver restarted 2 times, and its link went down and up, under one service',
              'the service killed: old handles are stale; the new one was told to use DHCP, and has a lease',
              'the service swapped, its state dropped: old handles are stale; the new one was told to use DHCP, and has a lease',
              'the service swapped 3 times under a stream:', 'bytes echoed, in order, in',
              'a listener and a UDP socket were kept, and so was the address')

        # The command line swapped by its own command.  `test cli` follows at once, before that swap may have been counted.
        check('service swap cli', send_command('service swap cli', timeout=30), 'A new command line takes over', 'Command Line Interface')

        # test cli -- the command line killed and swapped under a kernel command.  What is typed meanwhile waits for the new one,
        # which prompts only once the command has ended.  Also after the exact statistics.
        child.sendline('test cli')
        child.expect('test cli: the command line is', timeout=TIMEOUT)
        child.sendline('list filesystems')
        child.expect(PROMPT, timeout=180)        # three swaps and a kill, of up to 36 s each
        output = child.before
        check('test cli', output, 'PASS: command line test', 'handed over to', 'killed: process ')
        if output.count('Command Line Interface') != 1 or output.find('Command Line Interface') < output.find('PASS: command line test'):
            print('\nFAIL [test cli]: a command line prompted while the kernel command ran')
            failures += 1
        child.expect(PROMPT, timeout=TIMEOUT)
        check('test cli, typed ahead', child.before, 'list filesystems', 'Filesystem:')

        # `service swap` of what the command line's commands need
        check('service swap filesystem', send_command('service swap filesystem', timeout=30), "Service 'filesystem' swapped: version")
        check('list directory after the swaps', send_command('list directory services'), 'Directory Listing for /services', 'cli.svc'.upper())

        # test soak — two rounds of the scheduling, memory and concurrency soak that
        # make qemu-cli-soak and make hw-cli-soak run for an hour.  Last, so its tasks and statistics cannot
        # disturb the exact checks above.
        output = send_command('test soak --seconds=10', timeout=180)
        check('test soak', output, 'PASS: soak test')

        # Back to v0.1, through the v0.2 image's own trampoline.
        output = send_command('hypervisor update /hypervisor.bin')
        check('hypervisor update back', output, 'HYP: live update from v0.2 to v0.1', f'Hypervisor updated: now v0.1 (ABI {ABI})')
        output = send_command('test sleep', timeout=60)
        check('test sleep after the second update', output, 'PASS: sleep test')

    except pexpect.TIMEOUT:
        print('\nFAIL: timed out waiting for expected output')
        failures += 1
    except pexpect.EOF:
        print('\nFAIL: QEMU exited unexpectedly')
        failures += 1
    finally:
        child.terminate(force=True)

    try:
        # halt
        child.sendline('halt')
        child.expect(pexpect.EOF)
    except pexpect.TIMEOUT:
        print('\nFAIL: timed out waiting for halt')
        failures += 1
    finally:
        child.terminate(force=True)

    if usb_image is not None:
        try:
            os.unlink(usb_image)
        except OSError:
            pass

    print(f'\n{"PASSED" if failures == 0 else "FAILED"} — {failures} failure(s)')
    return 0 if failures == 0 else 1


def run_release(qemu: str, armstub: str, kernel: str, bundle: str, sdimage: str, machine: str, memory: str, dtb: str) -> int:
    """A release boots, runs its commands, and has neither the tests nor what only they use."""
    child = pexpect.spawn(
        f'{qemu} -M {machine}{cpu_flags(machine)}{f" -m {memory}" if memory else ""} -kernel {armstub}'
        f' -device loader,file={kernel},addr=0x80000,force-raw=on'
        f' -device loader,file={bundle},addr={BUNDLE_ADDRESS:#x},force-raw=on'
        f' -device loader,file={dtb},addr={DTB_ADDRESS:#x},force-raw=on'
        f' -drive file={sdimage},if=sd,format=raw -snapshot'
        f' -serial stdio -display none -no-reboot'
        f' -append "console=ttys0,57600 host=qemu stage2=audit devicetree={DTB_ADDRESS:#x}"',
        encoding='utf-8', timeout=TIMEOUT)
    child.logfile = sys.stdout

    failures = 0

    def check(label: str, output: str, expected: tuple = (), absent: tuple = ()) -> None:
        nonlocal failures
        problems = [f'"{text}" not found' for text in expected if text not in output] + [f'"{text}" found' for text in absent if text in output]
        failures += len(problems)
        print(f'\nFAIL [{label}]: {"; ".join(problems)}' if problems else f'\nPASS [{label}]')

    def send_command(command: str) -> str:
        child.sendline(command)
        child.expect(PROMPT)
        return child.before

    try:
        child.expect('Starting the command line')
        check('boot', child.before, ('Signatures checked at EL3', 'Stage-2 protection enabled', 'Stage-2 audit mode refused'), ('TEST KEY',))
        child.expect(PROMPT)

        # Every test is unknown: one the program had, one the kernel had, and none
        for command in ('test filesystem', 'test memory', 'test'):
            check(command, send_command(command), ('Unrecognized token: test',))

        check('list tasks', send_command('list tasks'), ('Kernel Main Task', '\ncli '), ('Kernel CLI',))

        listed = {kind: re.findall(r'^([a-z-]+) +(?:running|stopped|no device)', send_command(f'list {kind}'), re.MULTILINE) for kind in ('drivers', 'services')}
        wanted = {'drivers': ['hw-rng', 'console', 'video', 'sd-card', 'wifi', 'usb'], 'services': ['filesystem', 'network', 'cli']}
        check(f'list drivers, list services: {listed}', '', () if listed == wanted else (str(wanted),))

        check('list directory', send_command('list directory'), ('KERNEL8.IMG',), ('HELLO.BIN',))
        check('list directory drivers', send_command('list directory drivers'), ('SD_CARD.DRV',), ('TEST',))
        check('create file', send_command('create file release.txt'))
        check('list directory', send_command('list directory'), ('release.txt',))
        check('delete file', send_command('delete file release.txt'))
        check('list directory', send_command('list directory'), (), ('release.txt',))

        check('driver swap test-nic', send_command('driver swap test-nic'), ("There is no driver 'test-nic'",))
        check('driver load test-nic', send_command('driver load test-nic'), ("There is no file for a driver 'test-nic'",))
        check('driver swap sd-card', send_command('driver swap sd-card'), ("Driver 'sd-card' swapped",))

        for service in ('filesystem', 'network'):
            check(f'service swap {service}', send_command(f'service swap {service}'), (f"Service '{service}' swapped",))

        check('service swap cli', send_command('service swap cli'), ('A new command line takes over', 'Command Line Interface'))

        # QEMU's machines have no WiFi chip, so a release has no interface on them
        check('net', send_command('net'), (), ('tnic0',))
        check('net up', send_command('net up tnic0 10.0.2.15/24'), (), ('10.0.2.15/24 on',))
        check('ping', send_command('ping 10.0.2.2 1'), ('10.0.2.2: 1 sent, 0 received',))

        check('show diagnostics', send_command('show diagnostics'), ('Board Info:',))
        check('list statistics', send_command('list statistics'), ('programs.starts',))
        check('hypervisor update', send_command('hypervisor update /hypervisor.bin'), ('HYP: live update', f'(ABI {ABI})'))
        check('list directory after the update', send_command('list directory services'), ('CLI.SVC',))

        child.sendline('halt')
        child.expect('Halting')
    except (pexpect.TIMEOUT, pexpect.EOF) as error:
        print(f'\nFAIL [release]: {type(error).__name__}')
        failures += 1
    finally:
        child.terminate(force=True)

    print(f'\n{"PASSED" if failures == 0 else "FAILED"} — {failures} failure(s)')
    return 0 if failures == 0 else 1


def core_addresses(monitor: str) -> list:
    """Where each core is, asked of QEMU's monitor on a Unix socket."""
    import socket

    with socket.socket(socket.AF_UNIX) as connection:
        connection.settimeout(5)
        connection.connect(monitor)
        connection.sendall(b'info registers -a\nquit\n')
        answer = b''

        try:
            while chunk := connection.recv(65536):
                answer += chunk
        except (socket.timeout, ConnectionResetError):
            pass

    return [int(address, 16) for address in re.findall(rb'\bPC=([0-9a-f]+)', answer)]


def bundled_files(bundle: bytes) -> list[tuple[int, int]]:
    """Where the hypervisor and then each driver and service lie in a boot bundle: (offset, signed length)."""
    files = []
    offset, header = 0, 0x40

    while bundle[offset + header:offset + header + 4] == b'SIMG':
        length = int.from_bytes(bundle[offset + header + 0x10:offset + header + 0x18], 'little')
        files.append((offset, length))
        offset, header = (offset + length + 0xFFF) & ~0xFFF, 0

    return files


def bundle_refusals(qemu: str, armstub: str, kernel: str, bundle: str, sdimage: str, machine: str, memory: str) -> int:
    """The kernel stops, and says why, if a driver or service in the boot bundle is missing or altered.  Only without the screen's does it go on."""
    import tempfile

    with open(bundle, 'rb') as image:
        good = image.read()

    _, (console, console_length), (video, video_length), (sd_card, sd_card_length), (filesystem, filesystem_length), \
        (command_line, command_line_length) = bundled_files(good)

    def flipped(offset: int) -> bytes:
        return good[:offset] + bytes([good[offset] ^ 1]) + good[offset + 1:]

    cases = (
        ('console driver altered', flipped(console + console_length - 1), 'console', 'is not signed by a key'),
        ('SD card driver altered', flipped(sd_card + sd_card_length - 1), 'sd-card', 'is not signed by a key'),
        ('SD card driver missing', good[:sd_card] + good[filesystem:], 'sd-card', 'is not in the boot bundle'),
        ('filesystem service altered', flipped(filesystem + filesystem_length - 1), 'filesystem', 'is not signed by a key'),
        ('filesystem service missing', good[:filesystem] + good[command_line:], 'filesystem', 'is not in the boot bundle'),
        ('command line altered', flipped(command_line + command_line_length - 1), 'cli', 'is not signed by a key'),
        ('command line missing', good[:command_line] + bytes(0x1000), 'cli', 'is not in the boot bundle'),
        ('video driver altered', flipped(video + video_length - 1), None, "'bundle:video' is not signed by a key"),
        ('video driver missing', good[:video] + good[sd_card:], None, "'bundle:video' is not in the boot bundle"),
    )

    failures = 0

    for label, image, program, reason in cases:
        with tempfile.TemporaryDirectory(prefix='refusal-') as directory:
            path = os.path.join(directory, 'boot_bundle.bin')

            with open(path, 'wb') as output:
                output.write(image)

            child = pexpect.spawn(
                f'{qemu} -M {machine}{cpu_flags(machine)}{f" -m {memory}" if memory else ""} -kernel {armstub}'
                f' -device loader,file={kernel},addr=0x80000,force-raw=on'
                f' -device loader,file={path},addr={BUNDLE_ADDRESS:#x},force-raw=on'
                f' -drive file={sdimage},if=sd,format=raw'
                f' -serial stdio -display none -no-reboot -append "console=ttys0,57600 host=qemu"',
                encoding='utf-8', timeout=TIMEOUT)

            try:
                stopped = child.expect([f"The system can't run without the '{program}' (?:driver|service): check", PROMPT, pexpect.EOF, pexpect.TIMEOUT])
                output = child.before
                went_on = child.expect([PROMPT, pexpect.EOF, pexpect.TIMEOUT], timeout=3) == 0 if stopped == 0 else True
            finally:
                child.terminate(force=True)

        kind = 'stopped' if program is not None else 'went on'

        if (stopped == (0 if program is not None else 1)) and (went_on == (program is None)) and (reason in output):
            print(f'PASS [boot {kind}: {label}]')
        else:
            print(f'FAIL [boot {kind}: {label}]: outcome {stopped}, output:\n{output}')
            failures += 1

    return failures


def boot_refusals(qemu: str, armstub: str, kernel: str, bundle: str, machine: str, memory: str) -> int:
    """The supervisor starts nothing if either image isn't signed: no output, and every core still in its region."""
    import tempfile

    with open(kernel, 'rb') as image:
        good_kernel = image.read()
    with open(bundle, 'rb') as image:
        good_bundle = image.read()

    hypervisor_length = bundled_files(good_bundle)[0][1]

    def flipped(image: bytes, offset: int) -> bytes:
        return image[:offset] + bytes([image[offset] ^ 1]) + image[offset + 1:]

    # The signed-image header is at 0x40 in both, and 0x80 bytes long
    cases = (
        ('kernel, last byte changed', flipped(good_kernel, len(good_kernel) - 1), good_bundle),
        ('hypervisor, one byte changed', good_kernel, flipped(good_bundle, hypervisor_length // 2)),
        ('hypervisor of an impossible length', good_kernel, good_bundle[:0x50] + b'\xff' * 8 + good_bundle[0x58:]),
        ('no boot bundle', good_kernel, bytes(0x1000)),
        ('kernel, not signed', good_kernel[:0x40] + bytes(0x80) + good_kernel[0xC0:], good_bundle),
        ('hypervisor in the place of the kernel', good_bundle[:hypervisor_length], good_bundle),
    )

    failures = 0

    for label, kernel_image, bundle_image in cases:
        with tempfile.TemporaryDirectory(prefix='refusal-') as directory:
            paths = [os.path.join(directory, name) for name in ('kernel8.img', 'boot_bundle.bin', 'monitor')]

            for path, image in zip(paths, (kernel_image, bundle_image)):
                with open(path, 'wb') as output:
                    output.write(image)

            child = pexpect.spawn(
                f'{qemu} -M {machine}{cpu_flags(machine)}{f" -m {memory}" if memory else ""} -kernel {armstub}'
                f' -device loader,file={paths[0]},addr=0x80000,force-raw=on'
                f' -device loader,file={paths[1]},addr={BUNDLE_ADDRESS:#x},force-raw=on'
                f' -monitor unix:{paths[2]},server,nowait -serial stdio -display none -no-reboot',
                encoding='utf-8', timeout=REFUSAL_WAIT)

            try:
                outcome = child.expect([r'\S', pexpect.EOF, pexpect.TIMEOUT])
                cores = core_addresses(paths[2]) if outcome == 2 else []
            finally:
                child.terminate(force=True)

        if (outcome == 2) and (len(cores) == 4) and all(address < 0x40000 for address in cores):
            print(f'PASS [boot refused: {label}]')
        else:
            print(f'FAIL [boot refused: {label}]: outcome {outcome}, cores at {[hex(address) for address in cores]}')
            failures += 1

    return failures


def main() -> int:
    parser = argparse.ArgumentParser(description='RPIBareMetalOS QEMU regression test')
    parser.add_argument('--qemu',    required=True, help='Path to qemu-system-aarch64')
    parser.add_argument('--armstub', required=True, help='Path to armstub_minimal.elf')
    parser.add_argument('--kernel',  required=True, help='Path to kernel8.img')
    parser.add_argument('--bundle', required=True, help='Path to boot_bundle.bin')
    parser.add_argument('--release', action='store_true', help='The images are a RELEASE=1 build')
    parser.add_argument('--bundle-audit', default='',
                        help='Path to a boot_bundle.bin whose hypervisor is built with HYP_ALLOW_STAGE2_AUDIT=1, for pass 2')
    parser.add_argument('--sdimage', required=True, help='Path to sd.img')
    parser.add_argument('--machine', default='raspi3b',
                        help='QEMU machine model (default: raspi3b)')
    parser.add_argument('--memory',  default='',
                        help='RAM size passed to QEMU -m (default: machine default)')
    parser.add_argument('--dtb', default='',
                        help='Device tree loaded for pass 1; pass 2 always runs without one')
    args = parser.parse_args()

    if not args.release and not args.bundle_audit:
        parser.error('--bundle-audit is needed without --release')

    print(f'=== {args.machine}: images the supervisor must refuse ===')
    if boot_refusals(args.qemu, args.armstub, args.kernel, args.bundle, args.machine, args.memory) != 0:
        return 1

    print(f'\n=== {args.machine}: drivers the kernel must stop without ===')
    if bundle_refusals(args.qemu, args.armstub, args.kernel, args.bundle, args.sdimage, args.machine, args.memory) != 0:
        return 1

    if args.release:
        print(f'\n=== {args.machine}: release ===')
        return run_release(args.qemu, args.armstub, args.kernel, args.bundle, args.sdimage, args.machine, args.memory, args.dtb)

    print(f'\n=== {args.machine} Pass 1: default alignment ===')
    result = run(args.qemu, args.armstub, args.kernel, args.bundle, args.sdimage,
                 machine=args.machine, memory=args.memory, dtb=args.dtb, usb='direct')
    if result != 0:
        return result

    usb_topology = ', USB stick behind a hub' if args.machine == 'raspi3b' else ''
    print(f'\n=== {args.machine} Pass 2: strict_align=1, stage-2 audit mode, SD card at default speed, console at 115200 baud{usb_topology} ===')
    return run(args.qemu, args.armstub, args.kernel, args.bundle_audit, args.sdimage,
               machine=args.machine, memory=args.memory,
               extra_cmdline=' strict_align=1 sd_speed=default', usb='hub', baud=115200, audit=True)

if __name__ == '__main__':
    sys.exit(main())
