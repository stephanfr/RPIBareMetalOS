---
name: build-rpibaremetalos
description: >
  Build and package the RPIBareMetalOS bare-metal AArch64 operating system for
  Raspberry Pi. Use this skill when asked to build, compile, rebuild, package,
  or produce a bootable image for the RPi bare-metal OS project. Covers toolchain
  setup, building dependency libraries, building the main OS kernel, and producing
  the SD-card image directory ready to copy to a FAT32 microSD card.
argument-hint: 'Optional: clean | deps | os | all (default: all)'
---

# Build RPIBareMetalOS

## Project Overview

This is a bare-metal operating system for 64-bit Raspberry Pi (RPi 3B+ and RPi 4B),
written in C++20 / C17 / AArch64 assembly. It is cross-compiled from a Linux x86_64
(or native aarch64) host using the ARM GNU bare-metal toolchain
(`aarch64-none-elf-gcc`).

**Workspace root**: `/workspaces/RPIBareMetalOS/`

### Directory Layout

```
/workspaces/RPIBareMetalOS/
├── Makefile.toolchain.aarch64.mk   ← cross-compiler paths + flags (TOOLS ?= ~/dev_tools)
├── Makefile.aarch64.mk             ← thin wrapper — includes the toolchain file above
├── Makefile.toolchain.native.mk    ← native gcc paths + flags (for unit tests)
├── Makefile.native.mk              ← thin wrapper — includes the toolchain file above
├── Makefile.toolchain.arm64.mk     ← native ARM64 gcc paths + flags
├── Makefile.arm64.mk               ← thin wrapper — includes the toolchain file above
├── setup_dev_env.sh                ← one-time toolchain download + ~/dev_tools setup
├── .devcontainer/devcontainer.json ← dev container config
├── deps/
│   ├── minimalclib/                ← minimal C runtime library (no OS dependencies)
│   ├── minimalstdio/               ← minimal stdio (printf, etc.)
│   ├── minimalstdlib/              ← minimal C++ stdlib (containers, etc.)
│   ├── minimalcrypto/              ← cryptography (SHA-2, Ed25519, X25519, ChaCha20, Poly1305); EL1, EL2 and EL3
│   ├── fat32filesystem/            ← FAT32 filesystem driver
│   ├── minimaltcpip/               ← TCP/IP stack (ARP, IPv4, IPv6, ICMP, UDP, TCP, DHCP, DHCPv6, DNS)
│   └── baremetalbase/              ← base hardware abstraction
└── rpibaremetalos/
    ├── Makefile                    ← top-level: dispatches to aarch64.mk or test.mk
    ├── Makefile.aarch64.mk         ← cross-build rules (includes ../Makefile.aarch64.mk)
    ├── Makefile.test.mk            ← unit-test build rules
    ├── kernel/                     ← the kernel: include/, src/ (asm/, c/ sub-trees), link.template.ld
    ├── hypervisor/                 ← EL2, its own build
    ├── userland/                   ← EL0: runtime/, apps/ (hello.c), drivers/ and services/ (one directory each)
    ├── include/                    ← headers shared between components (uapi/ is the user ABI)
    ├── supervisor/image/supervisor.bin  ← pre-built ARM stub
    ├── redistrib/                  ← pre-built Broadcom firmware blobs + DTBs
    ├── resources/                  ← config.txt, cmdline.txt, sd.img (QEMU disk)
    └── image/debug/, image/release/ ← OUTPUT: all of a card's files, and nothing else
```

---

## Toolchain

### Location

The ARM GNU toolchain (`arm-gnu-toolchain-15.2.rel1-x86_64-aarch64-none-elf`) must
be accessible at:

```
~/dev_tools/arm-gnu-toolchain-15.2.rel1-x86_64-aarch64-none-elf/
```

This is the **default** value of the `TOOLS` make variable
(`TOOLS ?= ${HOME}/dev_tools` in `Makefile.toolchain.aarch64.mk`).

In the dev container the toolchain is pre-installed at `/opt/`. A symlink is
created automatically on container creation:

```
~/dev_tools/arm-gnu-toolchain-15.2.rel1-x86_64-aarch64-none-elf
  → /opt/arm-gnu-toolchain-15.2.rel1-x86_64-aarch64-none-elf
```

To create the symlink manually (if missing):

```bash
mkdir -p ~/dev_tools
ln -sf /opt/arm-gnu-toolchain-15.2.rel1-x86_64-aarch64-none-elf ~/dev_tools/
```

### Overriding TOOLS

`TOOLS` can be overridden without editing any file:

```bash
make TOOLS=/path/to/toolchains all
# or
export TOOLS=/path/to/toolchains && make all
```

### Verifying the Toolchain

```bash
~/dev_tools/arm-gnu-toolchain-15.2.rel1-x86_64-aarch64-none-elf/bin/aarch64-none-elf-gcc --version
```

---

## Dependency Libraries

The dep libraries live under `deps/`. Each has its own `Makefile` that dispatches
to `Makefile.aarch64.mk` (cross) or `Makefile.native.mk` (native/test).

Pre-built `.a` files are committed to the repo under `deps/<lib>/lib/aarch64/`.
**You only need to rebuild them if you change the library source.**

To rebuild all dependency libraries for AArch64:

```bash
cd /workspaces/RPIBareMetalOS/deps/minimalclib   && make aarch64
cd /workspaces/RPIBareMetalOS/deps/minimalstdio  && make aarch64
cd /workspaces/RPIBareMetalOS/deps/minimalstdlib && make aarch64
```

Expected output libraries:
- `deps/minimalclib/lib/aarch64/libminimalclib.a`
- `deps/minimalstdio/lib/aarch64/libminimalstdio.a`
- `deps/minimalstdlib/lib/aarch64/libminimalstdlib.a`

---

## Building the OS

### Normal Build (from `rpibaremetalos/`)

```bash
cd /workspaces/RPIBareMetalOS/rpibaremetalos
make all
```

This compiles all `.S`, `.c`, and `.cpp` sources under `kernel/src/` and `userland/`, links against the
dep libraries, and puts a card's files in `image/debug/`.

### Clean Build

```bash
cd /workspaces/RPIBareMetalOS/rpibaremetalos
make all_clean
```

### Make Targets

| Target      | Effect                                          |
|-------------|------------------------------------------------|
| `all`       | Build kernel8.img + assemble image/debug/       |
| `all_clean` | Clean then build                                |
| `clean`     | Remove all build artefacts                      |
| `test`      | Native unit-test build                          |
| `test-coverage` | Native build with gcov coverage              |

---

## Build Output

After `make all`, `rpibaremetalos/image/debug/` contains every file needed to boot
the RPi, and nothing else (`image/release/` after a release build).  What only QEMU and GDB need,
`sd.img` and the ELF files, is in `build/`:

| File | Description |
|------|-------------|
| `kernel8.img` | The OS kernel binary, signed (loaded by the GPU bootloader) |
| `boot_bundle.bin` | What must be in memory before the SD card can be read: the EL2 hypervisor, the console's and SD card's drivers, the filesystem service and the command line, each signed. The firmware loads it (`initramfs` in `config.txt`), so copy the matching `config.txt` too |
| `hypervisor.bin` | The EL2 hypervisor alone, signed: only for `hypervisor update`, not for booting |
| `supervisor.bin` | ARM stub — runs first on all 4 cores, and starts the kernel only if both signatures are good |
| `bcm2710-rpi-3-b-plus.dtb` | Device tree — RPi 3B+ |
| `bcm2711-rpi-4-b.dtb` | Device tree — RPi 4B |
| `config.txt` | GPU/bootloader configuration |
| `cmdline.txt` | Kernel command line |
| `hello.bin` | The EL0 test program (`userland/apps/hello.c`) that user tasks load from the boot partition. On a real card it is a separate file: copy it every time `hello.c` changes, or `test usertask` runs an old program |
| `drivers/*.drv`, `services/*.svc` | The signed EL0 drivers and services, which the kernel reads from `/drivers` and `/services` on the boot partition: at start for all but those in the boot bundle, and for `driver swap NAME` and `service swap NAME`. Copy both folders with every kernel; a driver or service whose file is missing stays down |
| `LICENCE.broadcom` | Required licence file for Broadcom firmware |

---

## Packaging / Loading onto the RPi

There is **no ISO**. Raspberry Pi bare-metal boots from a FAT32 microSD card.

1. Format a microSD card as FAT32 (single partition, no MBR OS type required).
2. Copy **everything** in `rpibaremetalos/image/debug/` to the root of the FAT32 partition:

```bash
# Example — adjust /dev/sdX1 to your SD card partition
mount /dev/sdX1 /mnt/sdcard
cp -r rpibaremetalos/image/debug/* /mnt/sdcard/
sync
umount /mnt/sdcard
```

3. Insert the card into the RPi and power on.

---

## QEMU Testing (no hardware required)

```bash
cd /workspaces/RPIBareMetalOS/rpibaremetalos
make qemu-regression        # full suite: RPi3 and RPi4, each in both alignment modes
make qemu-regression-rpi3   # RPi3 only (raspi3b)
make qemu-regression-rpi4   # RPi4 only (raspi4b, 2GB)
make qemu-cli-soak          # long-running CLI soak (RPi3)
```

The same soak runs on a board over its serial console (57600 baud, as in `cmdline.txt`).  It
does not build or deploy: copy `image/debug/` to the SD card first, boot to the CLI, then:

```bash
make hw-cli-soak SERIAL_PORT=/dev/ttyUSB0                    # one hour; console saved to soak-<time>.log
make hw-cli-soak SOAK_EXTRA_ARGS=--wait-for-boot             # start first, then power the board on
make hw-cli-soak SOAK_DURATION_SECONDS=600 SOAK_LOG=run.log
```

QEMU must be installed (`qemu-system-aarch64`). The dev container installs it
automatically via `postCreateCommand`.

---

## Common Failure Modes

| Symptom | Cause | Fix |
|---------|-------|-----|
| `aarch64-none-elf-gcc: not found` | `TOOLS` points to wrong location | Set `TOOLS` or create `~/dev_tools` symlink (see Toolchain section) |
| `cannot find -lminimalclib` | Dep libraries not built | Run dep build steps above |
| Board shows no output; green LED blinks in groups of 2 or 3 | The ARM stub refused the hypervisor in `boot_bundle.bin` (2) or `kernel8.img` (3) | Copy `supervisor.bin`, `boot_bundle.bin`, `kernel8.img` and `config.txt` from the same build |
| Boot halts with "The system can't run without the '...' driver" or "service" | One of the programs in the boot bundle is missing from `boot_bundle.bin`, or was refused | Copy `boot_bundle.bin` and `kernel8.img` from the same build |
| `supervisor.bin: No such file` | supervisor not present | File is pre-committed; run `git lfs pull` |
| `sd.img: No such file` | LFS file missing | Run `git lfs pull` |
| Linker errors about undefined refs | Stale dep `.a` files | Rebuild deps with `make aarch64` |
| `raspi4b` is not a valid machine | Distro QEMU predates RPi4 support | Build QEMU >= 9.1 (`.devcontainer/install_qemu.sh`) -- the first version whose BCM2838 model has EMMC2 |
| SD card fails to initialize under QEMU | `host=qemu` missing from `-append` | Add it; the OS defaults to `host=hardware` and says so in the log |

---

## Full Clean-Slate Build Sequence

If starting from scratch or after a toolchain change, run these steps in order:

```bash
# 1. Ensure toolchain is accessible
mkdir -p ~/dev_tools
ln -sf /opt/arm-gnu-toolchain-15.2.rel1-x86_64-aarch64-none-elf ~/dev_tools/

# 2. Rebuild dependency libraries
cd /workspaces/RPIBareMetalOS/deps/minimalclib   && make aarch64
cd /workspaces/RPIBareMetalOS/deps/minimalstdio  && make aarch64
cd /workspaces/RPIBareMetalOS/deps/minimalstdlib && make aarch64

# 3. Build the OS
cd /workspaces/RPIBareMetalOS/rpibaremetalos && make all_clean

# 4. Verify output
ls -lh /workspaces/RPIBareMetalOS/rpibaremetalos/image/debug/
```
