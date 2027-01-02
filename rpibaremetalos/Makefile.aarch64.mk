# Copyright 2023 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

include ../Makefile.aarch64.mk

#  RELEASE=1 leaves out the tests that run on a board, with the programs, channels and rights that only they need: code within
#      WITH_TESTS.  It has a build directory of its own, build/release.
#
#  image/debug and image/release each hold what goes on a card, all of it and nothing else.  The build empties the directory first, and
#      fills the emulator's card (sd.img, in the build directory) from it.

ifeq ($(RELEASE),1)
RELEASE_DIR := /release
else
TEST_DEFINES := -DWITH_TESTS
endif

SRC_ROOT := kernel/src
BUILD_ROOT := build$(RELEASE_DIR)
IMAGE_DIR   := image$(if $(RELEASE_DIR),$(RELEASE_DIR),/debug)

QEMU                   ?= qemu-system-aarch64
QEMU_REGRESSION_SCRIPT := test/tools/qemu_regression_test.py
CLI_SOAK_SCRIPT        := test/tools/cli_soak_test.py
QEMU_RPI3_MACHINE      ?= raspi3b
QEMU_RPI4_MACHINE      ?= raspi4b
QEMU_RPI4_MEMORY       ?= 2G

#  Count at the real boards' crystal frequency, which the kernel writes to CNTFRQ_EL0; QEMU's default is
#  62.5 MHz.  Keep in step with test/tools/qemu_machines.py.
QEMU_RPI3_CPU_FLAGS    := -global cortex-a53-arm-cpu.cntfrq=19200000
QEMU_RPI4_CPU_FLAGS    := -global cortex-a72-arm-cpu.cntfrq=54000000

#  The boards' device trees, loaded where the kernel is told to look for them (devicetree= on the command line), since
#  QEMU loads the supervisor's ELF over the word the firmware would fill.  Keep DTB_ADDRESS in step with
#  qemu_regression_test.py.
QEMU_DTB_ADDRESS       := 0x30000000
QEMU_RPI3_DTB          := redistrib/bcm2710-rpi-3-b-plus.dtb
QEMU_RPI4_DTB          := redistrib/bcm2711-rpi-4-b.dtb
QEMU_DTB_FLAGS          = -device loader,file=$(1),addr=$(QEMU_DTB_ADDRESS),force-raw=on

SOAK_DURATION_SECONDS          ?= 3600
SOAK_MIN_INTERVAL_SECONDS      ?= 0.2
SOAK_MAX_INTERVAL_SECONDS      ?= 1.0
SOAK_PROGRESS_INTERVAL_SECONDS ?= 30
SOAK_SEED                      ?=
SOAK_EXTRA_ARGS                ?=
SOAK_LOG                       ?= soak-$(shell date +%Y%m%d-%H%M%S).log

SERIAL_PORT                    ?= /dev/ttyUSB0
SERIAL_BAUD                    ?= 57600

BUILD_DIRS := $(IMAGE_DIR) $(BUILD_ROOT) $(BUILD_ROOT)/user\
$(BUILD_ROOT)/asm \
$(BUILD_ROOT)/crypto \
$(BUILD_ROOT)/c \
$(BUILD_ROOT)/c/utility \
$(BUILD_ROOT)/c/platform \
$(BUILD_ROOT)/c/platform/rpi3 \
$(BUILD_ROOT)/c/platform/rpi4 \
$(BUILD_ROOT)/c/platform/rpi5 \
$(BUILD_ROOT)/c/devices \
$(BUILD_ROOT)/c/devices/rpi3 \
$(BUILD_ROOT)/c/devices/rpi4 \
$(BUILD_ROOT)/c/devices/rpi5 \
$(BUILD_ROOT)/c/devices/video \
$(BUILD_ROOT)/c/net \
$(BUILD_ROOT)/c/isr \
$(BUILD_ROOT)/c/filesystem \
$(BUILD_ROOT)/c/services \
$(BUILD_ROOT)/c/services/stats_db \
$(BUILD_ROOT)/c/task \
$(BUILD_ROOT)/c/userspace_api \
$(BUILD_ROOT)/c/cli

ASM_DIRS   := asm
C_DIRS     := c \
			  c/utility \
			  c/platform \
			  c/platform/rpi3 \
			  c/platform/rpi4 \
			  c/platform/rpi5 \
			  c/devices \
			  c/devices/rpi3 \
			  c/devices/rpi4 \
			  c/devices/rpi5 \
			  c/devices/video \
			  c/net \
			  c/isr \
			  c/filesystem \
			  c/services \
			  c/services/stats_db \
			  c/task \
			  c/userspace_api \
			  c/cli
CPP_DIRS   := c \
			  c/utility \
			  c/platform \
			  c/platform/rpi3 \
			  c/platform/rpi4 \
			  c/platform/rpi5 \
			  c/devices \
			  c/devices/rpi3 \
			  c/devices/rpi4 \
			  c/devices/rpi5 \
			  c/devices/video \
			  c/net \
			  c/isr \
			  c/filesystem \
			  c/services \
			  c/services/stats_db \
			  c/task \
			  c/userspace_api \
			  c/cli

ASM_SRC_DIRS := $(addprefix $(SRC_ROOT)/,$(ASM_DIRS))
C_SRC_DIRS   := $(addprefix $(SRC_ROOT)/,$(C_DIRS))
CPP_SRC_DIRS := $(addprefix $(SRC_ROOT)/,$(CPP_DIRS))

ELF := $(BUILD_ROOT)/kernel8.elf
IMG := $(IMAGE_DIR)/kernel8.img
SYM := $(BUILD_ROOT)/kernel8.sym

ASM_SRC := $(foreach sdir,$(ASM_SRC_DIRS),$(wildcard $(sdir)/*.S))
C_SRC   := $(foreach sdir,$(C_SRC_DIRS),$(wildcard $(sdir)/*.c))
CPP_SRC := $(foreach sdir,$(CPP_SRC_DIRS),$(wildcard $(sdir)/*.cpp))

#  The kernel's part of the command line is its tests, and the embedded images are for one of them.

ifeq ($(RELEASE),1)
ASM_SRC := $(filter-out %/embedded_images.S,$(ASM_SRC))
CPP_SRC := $(filter-out $(SRC_ROOT)/c/cli/% %/embedded_images.cpp,$(CPP_SRC))
endif

OBJ := $(patsubst $(SRC_ROOT)/asm/%.S,$(BUILD_ROOT)/asm/%.o,$(ASM_SRC)) $(patsubst $(SRC_ROOT)/c/%.c,$(BUILD_ROOT)/c/%.o,$(C_SRC)) $(patsubst $(SRC_ROOT)/c/%.cpp,$(BUILD_ROOT)/c/%.o,$(CPP_SRC))

#  Auto-generated header dependency files (one .d per .o). -MMD emits them during
#  compilation; the -include at the bottom of this file pulls them back in so that
#  editing a header rebuilds every object that includes it (e.g. inline GetCoreID).
#  Signature checking, built here as EL2 and EL3 need it: general registers only, and calling nothing.

CRYPTO_ROOT := crypto
include $(CRYPTO_ROOT)/crypto.mk

CRYPTO_OBJ := $(patsubst $(CRYPTO_ROOT)/src/%.cpp,$(BUILD_ROOT)/crypto/%.o,$(CRYPTO_SRC))
OBJ += $(CRYPTO_OBJ)

DEPS := $(OBJ:.o=.d)

C_FLAGS += $(TEST_DEFINES)
CPP_FLAGS += $(TEST_DEFINES)

#  minimalcrypto first: minimaltcpip has a chacha20.h of its own.

INCLUDE_DIRS := -I../deps/minimalcrypto/include -I../deps/fat32filesystem/include -I../deps/minimalclib/include -I../deps/minimalstdio/include -I../deps/minimalstdlib/include -I../deps/minimaltcpip/include -Ikernel/config -Ikernel/include -Iinclude -I$(CRYPTO_ROOT)/include -I$(BUILD_ROOT)/generated $(INCLUDE_DIRS)
LDFLAGS += -L../deps/minimaltcpip/lib/aarch64 -L../deps/minimalclib/lib/aarch64 -L../deps/minimalstdio/lib/aarch64 -L../deps/minimalstdlib/lib/aarch64 -L../deps/minimalcrypto/lib/aarch64
LDLIBS = -lminimaltcpip -lminimalcrypto -lminimalstdio -lminimalstdlib -lminimalclib

#  The libraries under ../deps are built here rather than trusted as prebuilt archives.  They
#  share headers with the kernel -- minstd::unique_ptr, for one, is inline and its layout is
#  baked into both sides -- so an archive built against older headers links cleanly and then
#  corrupts memory at runtime.  Each sub-make is incremental (a no-op when nothing changed),
#  and the kernel relinks only when an archive's timestamp actually moves.

DEPS_ROOT := ../deps
DEP_LIB_NAMES := minimalclib minimalstdio minimalstdlib fat32filesystem minimaltcpip minimalcrypto
DEP_LIBS := $(foreach lib,$(DEP_LIB_NAMES),$(DEPS_ROOT)/$(lib)/lib/aarch64/lib$(lib).a)

LINKER_SCRIPT_TEMPLATE=kernel/link.template.ld
LINKER_SCRIPT=$(BUILD_ROOT)/link.ld

#  Rule R2: code that can run BEFORE the high-VA jump must not load a symbol's address
#  from the literal pool.  `ldr xN, =symbol` assembles to a PC-relative load of the LINKED
#  (high) value, which is unmapped at a physical PC; use adrp/adr, which are correct at
#  either PC.  The failure mode is a dead board with no console, so catch it at build time.
#
#  Two escape hatches, both comments on the offending line itself (this grep is
#  line-oriented, so a marker on the following line rescues nothing):
#
#    PHYSICAL-ENTRY-POINT  it really is a symbol address, but it is converted to physical
#                          on the next line and handed to a core whose MMU is off.
#    LINKER-CONSTANT       it is not an address -- it is a linker-computed count
#                          (symbol = end - start), so R2 does not apply.
#
#  The pattern only matches names beginning `__` or `running_in_`, so =S_KERNEL_VA_BASE,
#  =TCREL1VAL, =MIDR_EL1_*, =RPI_BOARD_ENUM_* and the *_running_at_high_va jump targets
#  are all outside it by construction.

BOOT_ASM := $(addprefix $(SRC_ROOT)/asm/,start.S mmu.S get_boot_time_settings.S identify_board_type.S)

check_boot_asm:
	@if grep -nE 'ldr[[:space:]]+[xw][0-9]+,[[:space:]]*=(__|running_in_)' $(BOOT_ASM) \
	    | grep -vE 'PHYSICAL-ENTRY-POINT|LINKER-CONSTANT' ; then \
	    echo "ERROR: symbol-address literal load in the boot path.  Use adrp/adr (rule R2 in Makefile.aarch64.mk)."; \
	    exit 1; \
	fi

all: checkdirs check_boot_asm check_crypto_self_contained $(IMG)

#  Default target: clean build + regression gate.  Fails immediately if the
#  regression script exits non-zero (Make propagates the exit code).
.DEFAULT_GOAL := ci

ci: clean all qemu-regression

all_clean: clean all

#  ---- User space ------------------------------------------------------------
#
#  Everything in userland/ runs at EL0: applications (apps/), drivers (drivers/), services (services/), and the runtime they link
#      (runtime/).  A user image is a FIXED-ADDRESS flat binary linked at USER_IMAGE_BASE, with a 40-byte
#      UserImageHeader at offset 0 so the loader can tell text, statistics and data apart (a flat binary has no section
#      table).  It is built with its own flags and its own linker script and shares NOTHING with the kernel link --
#      runtime/syscalls.S deliberately duplicates the sc_* stubs rather than linking the kernel's copies.  Its include
#      paths are include/uapi, the user ABI, and userland/'s own, so a user program cannot include a kernel header.

#  Rewritten only when the keys change, so choosing others signs again.

SIGNING_STAMP := $(BUILD_ROOT)/signing_key
SIGNING_CHOICES := $(RELEASE) $(SIGNING_KEYS) $(SIGNING_KEY_ID) $(SIGNING_KEY)
$(shell mkdir -p $(BUILD_ROOT); echo '$(SIGNING_CHOICES)' | cmp -s - $(SIGNING_STAMP) || echo '$(SIGNING_CHOICES)' > $(SIGNING_STAMP))

#  The keys whose drivers and services this kernel runs.

SIGNING_KEYS_HEADER := $(BUILD_ROOT)/generated/signing_keys.h

$(SIGNING_KEYS_HEADER): $(SIGNING_TOOL) $(SIGNING_STAMP) $(foreach key,$(SIGNING_KEYS),$(lastword $(subst :, ,$(key))))
	@mkdir -p $(@D)
	$(MAKE_SIGNING_KEYS_HEADER) > $@.partial
	mv $@.partial $@

$(BUILD_ROOT)/c/task/user_binary_loader.o $(BUILD_ROOT)/c/services/program_finder.o: $(SIGNING_KEYS_HEADER)

USERLAND_DIR  := userland
RUNTIME_DIR   := $(USERLAND_DIR)/runtime
APPS_DIR      := $(USERLAND_DIR)/apps
DRIVERS_DIR   := $(USERLAND_DIR)/drivers
SERVICES_DIR  := $(USERLAND_DIR)/services
USER_BUILD    := $(BUILD_ROOT)/user
USER_BIN      := $(USER_BUILD)/hello.bin
USER_ELF      := $(USER_BUILD)/hello.elf
USER_LD_TEMPLATE := $(RUNTIME_DIR)/user.template.ld
USER_LD       := $(USER_BUILD)/user.ld
USER_RUNTIME  := $(RUNTIME_DIR)/crt0.S $(RUNTIME_DIR)/syscalls.S
USER_SRC      := $(USER_RUNTIME) $(RUNTIME_DIR)/user_string.c $(APPS_DIR)/hello.c

#  A driver also links the rest of the runtime (the string functions, C++'s support) and the code drivers share.

DRIVER_RUNTIME := $(USER_RUNTIME) $(wildcard $(RUNTIME_DIR)/*.c) $(wildcard $(RUNTIME_DIR)/*.cpp)
DRIVER_LIB_SRC := $(wildcard $(DRIVERS_DIR)/lib/*.c) $(wildcard $(DRIVERS_DIR)/lib/*.cpp)

#  The EL0 drivers and services: user images like hello.bin, one per userland/drivers/<name>/ or userland/services/<name>/.  Those
#      needed to reach the SD card's files, the screen's driver and the command line are in the boot bundle.  All go in /drivers and /services on its boot
#      partition, where `driver swap` and `service swap` find the bundle's too.

BUNDLE_DRIVERS := console video sd_card
CARD_DRIVERS := hw_rng wifi usb

ifneq ($(RELEASE),1)
CARD_DRIVERS += test_nic test_echo test_boot

#  What the tests load from elsewhere, or show is refused: in /tests, or the kernel would look at them at its start.

TEST_DRIVERS := test_echo_altered test_echo_failing test_echo_no_device test_echo_no_channel \
                test_late test_late_altered test_takes_channel test_takes_system test_takes_device
endif

USER_DRIVERS := $(BUNDLE_DRIVERS) $(CARD_DRIVERS)

BUNDLE_SERVICES := filesystem cli
CARD_SERVICES := network
USER_SERVICES := $(BUNDLE_SERVICES) $(CARD_SERVICES)

USER_FLAGS    := -ffreestanding -nostdlib -nostartfiles -static -no-pie -Wl,--build-id=none \
                 -mcpu=cortex-a53 -mstrict-align -mno-outline-atomics -O1 -Wall -Iinclude/uapi -I$(RUNTIME_DIR) \
                 -fno-tree-loop-distribute-patterns $(TEST_DEFINES)

USER_C_FLAGS  := -std=c17

#  C++ at EL0 has no exceptions, RTTI or heap, and no libstdc++: runtime/cxx_runtime.cpp holds what it needs instead.

USER_CXX_FLAGS := -std=c++20 -fno-exceptions -fno-rtti -fno-unwind-tables -fno-asynchronous-unwind-tables \
                  -fno-threadsafe-statics -fno-use-cxa-atexit

#  The CYW43455's firmware (Pi 4 and Pi 5) is under the Cypress/Infineon licence, so it is never committed:
#      `make wifi-firmware` fetches it from a pinned commit of RPi-Distro's firmware-nonfree, checks it, and keeps it
#      in $(WIFI_FIRMWARE_DIR); each image build then puts it in /firmware on the boot partition, where the kernel
#      loads it from.  The "minimal" image, as Circle uses: it has the firmware's own WPA2 supplicant (idsup), which
#      the "standard" one at this commit (7.45.265) dropped for SAE.

WIFI_FIRMWARE_DIR := wifi-firmware
WIFI_FIRMWARE_COMMIT := c9d3ae6584ab79d19a4f94ccf701e888f9f87a53
WIFI_FIRMWARE_URL := https://github.com/RPi-Distro/firmware-nonfree/raw/$(WIFI_FIRMWARE_COMMIT)/debian/config/brcm80211

.PHONY: wifi-firmware
wifi-firmware:
	@mkdir -p $(WIFI_FIRMWARE_DIR)
	curl -sfL -o $(WIFI_FIRMWARE_DIR)/brcmfmac43455-sdio.bin $(WIFI_FIRMWARE_URL)/cypress/cyfmac43455-sdio-minimal.bin
	curl -sfL -o $(WIFI_FIRMWARE_DIR)/brcmfmac43455-sdio.txt $(WIFI_FIRMWARE_URL)/brcm/brcmfmac43455-sdio.txt
	curl -sfL -o $(WIFI_FIRMWARE_DIR)/brcmfmac43455-sdio.clm_blob $(WIFI_FIRMWARE_URL)/cypress/cyfmac43455-sdio.clm_blob
	cd $(WIFI_FIRMWARE_DIR) && printf '%s  %s\n' \
		3075cb0bdc4b28ed4f08e01b1a216d0ebc70f4022d9d3272a4a43b3c90456e60 brcmfmac43455-sdio.bin \
		ca709be81a78bdb6932936374f39943acbd7af07fae6151011127599a3ce9e3d brcmfmac43455-sdio.txt \
		9823842cae9fb9a5dd1e5fb31f595516ec7deee341354bef30bb3026eee29cc1 brcmfmac43455-sdio.clm_blob | sha256sum -c

#  sd.img is a whole-disk image with an MBR, not a bare filesystem, so mtools needs the
#  byte offset of the partition to write into -- plain "::" gives "non DOS media".
#  Partition 1 ("RPI BOOT", LBA 2048) is the boot partition that already holds kernel8.img
#  and cmdline.txt, so the user binary belongs there too.

SD_BOOT_PARTITION_OFFSET ?= 1048576

#  The user linker script is a template, so the image's link address comes from
#  include/uapi/user_address_space.h, the same header the kernel loads it by.

$(USER_LD): $(USER_LD_TEMPLATE) $(wildcard include/uapi/*.h)
	@mkdir -p $(USER_BUILD)
	$(CPREPROCESSOR) -P -Iinclude/uapi $(USER_LD_TEMPLATE) -o $(USER_LD)

$(USER_BIN): $(USER_SRC) $(USER_LD) $(wildcard include/uapi/*.h)
	$(CC) $(USER_FLAGS) $(USER_C_FLAGS) -T $(USER_LD) -o $(USER_ELF) $(USER_SRC)
	$(OBJCOPY) -O binary $(USER_ELF) $(USER_BIN)

#  A driver is userland/drivers/<name>/*.c and *.cpp, one of them <name>_driver.c or .cpp with its main(), plus the
#      shared drivers/lib and the runtime.  Its C++ compiles to objects first, with its own flags, then links with the C.

DRIVER_INCLUDES = -I$(DRIVERS_DIR)/lib -I$(DRIVERS_DIR)/$*

.SECONDEXPANSION:
$(USER_BUILD)/%_driver.bin: $(DRIVER_RUNTIME) $(DRIVER_LIB_SRC) $$(wildcard $(DRIVERS_DIR)/$$*/*.c $(DRIVERS_DIR)/$$*/*.cpp) \
                            $$(wildcard $(DRIVERS_DIR)/$$*/*.h) $(wildcard $(DRIVERS_DIR)/lib/*.h) $(wildcard $(RUNTIME_DIR)/*.h) \
                            $(USER_LD) $(wildcard include/uapi/*.h)
	@mkdir -p $(USER_BUILD)/$*_objects
	rm -f $(USER_BUILD)/$*_objects/*.o
	for source in $(filter %.cpp,$^); do \
		$(CC) $(USER_FLAGS) $(USER_CXX_FLAGS) $(DRIVER_INCLUDES) -c $$source -o $(USER_BUILD)/$*_objects/$$(basename $$source .cpp).o || exit 1; \
	done
	$(CC) $(USER_FLAGS) $(USER_C_FLAGS) $(DRIVER_INCLUDES) -T $(USER_LD) -o $(USER_BUILD)/$*_driver.elf $(filter %.S %.c,$^) $(USER_BUILD)/$*_objects/*.o
	$(OBJCOPY) -O binary $(USER_BUILD)/$*_driver.elf $@

#  A service is userland/services/<name>/*.cpp, and links the OS's libraries, so it has objects of its own.  Only a service sees kernel
#      headers, for the interfaces a library shares with the kernel; EL0 can use no kernel state through them.
#
#      $(eval $(call SERVICE,name,the sources it takes from elsewhere,flags,libraries in link order))

ifeq ($(RELEASE),1)
SERVICE_TESTS := $(wildcard $(SERVICES_DIR)/*/test_*.cpp)
endif

define SERVICE
$(1)_SRC := $$(filter-out $$(SERVICE_TESTS),$$(wildcard $$(SERVICES_DIR)/$(1)/*.cpp)) $$(USERLAND_DIR)/library/library_support.cpp $$(RUNTIME_DIR)/cxx_runtime.cpp $(2)
$(1)_OBJ := $$(addprefix $$(USER_BUILD)/$(1)_objects/,$$(notdir $$($(1)_SRC:.cpp=.o)))

vpath %.cpp $$(sort $$(dir $$($(1)_SRC)))

$$($(1)_OBJ): $$(USER_BUILD)/$(1)_objects/%.o: %.cpp
	@mkdir -p $$(@D)
	$$(CC) $$(USER_FLAGS) $$(USER_CXX_FLAGS) $(3) -I$$(SERVICES_DIR)/$(1) -I$$(USERLAND_DIR)/library $$(INCLUDE_DIRS) -MMD -MP -c $$< -o $$@

$$(USER_BUILD)/$(1)_service.bin: $$($(1)_OBJ) $$(USER_RUNTIME) $$(USER_LD) $$(DEP_LIBS)
	$$(CC) $$(USER_FLAGS) -T $$(USER_LD) -o $$(USER_BUILD)/$(1)_service.elf $$(USER_RUNTIME) $$($(1)_OBJ) \
		$$(foreach lib,$(4),$$(DEPS_ROOT)/$$(lib)/lib/aarch64/lib$$(lib).a)
	$$(OBJCOPY) -O binary $$(USER_BUILD)/$(1)_service.elf $$@

-include $$($(1)_OBJ:.o=.d)
endef

#  fat32filesystem without its locks, which a program of one thread doesn't need, and the kernel's plain code that it calls.

$(eval $(call SERVICE,filesystem,\
	$(wildcard ../deps/fat32filesystem/src/*.cpp) $(addprefix kernel/src/c/services/,os_entity_registry.cpp uuid.cpp murmur_hash.cpp) kernel/src/c/devices/block_io.cpp,\
	-DFILESYSTEM_LOCKING=0,minimalstdio minimalstdlib minimalclib))

$(eval $(call SERVICE,network,,,minimaltcpip minimalcrypto minimalstdio minimalstdlib minimalclib))

$(eval $(call SERVICE,cli,\
	$(addprefix kernel/src/c/,cli/command_parser.cpp platform/device_tree.cpp net/network_calls.cpp devices/usb_calls.cpp devices/wifi_scan.cpp devices/wifi_join.cpp),,\
	minimaltcpip minimalcrypto minimalstdio minimalstdlib minimalclib))

#  test-echo is hello.bin, run as a driver.

$(USER_BUILD)/test_echo_driver.bin: $(USER_BIN)
	/bin/cp $< $@

#  The same programs with fewer rights, for swaps that are refused

$(USER_BUILD)/test_echo_no_device_driver.bin: $(USER_BUILD)/test_echo_driver.bin
	/bin/cp $< $@

$(USER_BUILD)/test_echo_no_channel_driver.bin: $(USER_BUILD)/test_echo_failing_driver.bin
	/bin/cp $< $@

#  One driver, as the kernel finds it at its start, as it is loaded later, and as it is refused

$(foreach driver,boot late takes_channel takes_system takes_device,$(USER_BUILD)/test_$(driver)_driver.bin): $(USER_BUILD)/test_found_driver.bin
	/bin/cp $< $@

#  The file of a driver or service is a signed header, its record and its image (include/uapi/program_record.h).  The record gives the
#      version that is signed, at offset 0x84 of the file.

DRIVER_FILES := $(foreach driver,$(USER_DRIVERS),$(USER_BUILD)/$(driver).drv)
SERVICE_FILES := $(foreach service,$(USER_SERVICES),$(USER_BUILD)/$(service).svc)

RECORD_TOOL := userland/tools/program_record.py
PROGRAM_RECORD := python3 $(RECORD_TOOL)
RECORD_FLAGS := $(if $(filter 1,$(RELEASE)),,--with-tests)

#  From the image and the record, the first two prerequisites

define MAKE_PROGRAM_FILE
	$(PROGRAM_RECORD) make --uapi include/uapi $(RECORD_FLAGS) $(word 2,$^) $(USER_BUILD)/$*_record.bin
	{ head -c 128 /dev/zero; cat $(USER_BUILD)/$*_record.bin $<; } > $@.unsigned
	$(SIGN_IMAGE) --type program --image-version-at 0x84 --header-offset 0 $@.unsigned $@
endef

PROGRAM_FILE_TOOLS := $(RECORD_TOOL) $(wildcard include/uapi/*.h) $(SIGNING_TOOL) $(SIGNING_KEY) $(SIGNING_STAMP)

$(USER_BUILD)/%.drv: $(USER_BUILD)/%_driver.bin $(DRIVERS_DIR)/records/%.record $(PROGRAM_FILE_TOOLS)
	$(MAKE_PROGRAM_FILE)

$(USER_BUILD)/%.svc: $(USER_BUILD)/%_service.bin $(SERVICES_DIR)/records/%.record $(PROGRAM_FILE_TOOLS)
	$(MAKE_PROGRAM_FILE)

#  What the tests show is refused: a genuine file with a byte of its image changed.

$(USER_BUILD)/test_echo_altered.drv $(USER_BUILD)/test_late_altered.drv: $(USER_BUILD)/%_altered.drv: $(USER_BUILD)/%.drv
	/bin/cp $< $@
	printf '\377' | dd of=$@ bs=1 seek=8192 conv=notrunc status=none
	! cmp -s $< $@

#  The tests' programs: hello.bin again, each with the rights of its record, as a program has only those of its file.

ifneq ($(RELEASE),1)
TEST_PROGRAM_FILES := $(patsubst $(APPS_DIR)/records/%.record,$(USER_BUILD)/%.exe,$(wildcard $(APPS_DIR)/records/*.record))
TEST_PROGRAM_FILES += $(foreach driver,$(TEST_DRIVERS),$(USER_BUILD)/$(driver).drv)
endif

$(USER_BUILD)/%.exe: $(USER_BIN) $(APPS_DIR)/records/%.record $(PROGRAM_FILE_TOOLS)
	$(MAKE_PROGRAM_FILE)

user: checkdirs $(DRIVER_FILES) $(SERVICE_FILES) $(TEST_PROGRAM_FILES)

BUNDLE_PROGRAM_FILES := $(foreach driver,$(BUNDLE_DRIVERS),$(USER_BUILD)/$(driver).drv) $(foreach service,$(BUNDLE_SERVICES),$(USER_BUILD)/$(service).svc)
HYPERVISOR_TEST_IMAGES := $(foreach kind,valid old kernel,hypervisor/image/update_test_$(kind).bin)

#  .incbin isn't in the assembler's dependency output, so the object names its images here.

$(BUILD_ROOT)/asm/embedded_images.o: $(HYPERVISOR_TEST_IMAGES)

SUPERVISOR_ROOT    := supervisor
SUPERVISOR_ELF     := $(SUPERVISOR_ROOT)/image$(RELEASE_DIR)/supervisor.elf
SUPERVISOR_BIN     := $(SUPERVISOR_ROOT)/image$(RELEASE_DIR)/supervisor.bin

#  Built once here, so that these builds only find it up to date.

supervisor hypervisor hypervisor-update-test hypervisor-audit-test: | $(DEPS_ROOT)/minimalcrypto/lib/aarch64/libminimalcrypto.a

.PHONY: supervisor
supervisor:
	$(MAKE) -C $(SUPERVISOR_ROOT)

#  An empty recipe, so make re-reads the files' timestamps after the sub-make: without one it keeps the old ones and
#      an incremental build leaves the copies of them stale.

$(SUPERVISOR_ELF) $(SUPERVISOR_BIN): supervisor
	@:

#  The EL2 hypervisor is its own build, and boots from the boot bundle, so it can be updated without a
#      kernel rebuild: 'make hypervisor' rebuilds only it.  The kernel refuses to boot without a compatible one.

HYPERVISOR_ROOT := hypervisor
HYPERVISOR_ELF  := $(HYPERVISOR_ROOT)/image$(RELEASE_DIR)/hypervisor.elf
HYPERVISOR_BIN  := $(HYPERVISOR_ROOT)/image$(RELEASE_DIR)/hypervisor.bin
HYPERVISOR_UNSIGNED_BIN := $(HYPERVISOR_ROOT)/image$(RELEASE_DIR)/hypervisor_unsigned.bin

.PHONY: hypervisor
hypervisor:
	$(MAKE) -C $(HYPERVISOR_ROOT)
	@mkdir -p $(BUILD_ROOT)
	/bin/cp $(HYPERVISOR_ELF) $(HYPERVISOR_BIN) $(BUILD_ROOT)/.

#  An empty recipe, so make re-reads the files' timestamps after the sub-make: without one it keeps the old ones and
#      an incremental build leaves kernel8.img and sd.img stale.

$(HYPERVISOR_ELF) $(HYPERVISOR_BIN) $(HYPERVISOR_UNSIGNED_BIN) $(HYPERVISOR_TEST_IMAGES): hypervisor
	@:

#  A second build reporting v0.2, put on the SD image next to hypervisor.bin for the live-update regression test
#      ('hypervisor update /hypervisor_v0_2.bin', then back with 'hypervisor update /hypervisor.bin').

HYPERVISOR_UPDATE_TEST_BIN := $(HYPERVISOR_ROOT)/image/v0_2/hypervisor.bin

.PHONY: hypervisor-update-test
hypervisor-update-test:
	$(MAKE) -C $(HYPERVISOR_ROOT) BUILD_ROOT=build/v0_2 IMAGE_DIR=image/v0_2 HYP_EXTRA_FLAGS=-DHYPERVISOR_VERSION_MINOR=2

$(HYPERVISOR_UPDATE_TEST_BIN): hypervisor-update-test
	@:

#  The regression's audit pass boots this one: the default build refuses stage2=audit.

HYPERVISOR_AUDIT_TEST_BIN := $(HYPERVISOR_ROOT)/image/audit/hypervisor.bin

.PHONY: hypervisor-audit-test
hypervisor-audit-test:
	$(MAKE) -C $(HYPERVISOR_ROOT) BUILD_ROOT=build/audit IMAGE_DIR=image/audit HYP_ALLOW_STAGE2_AUDIT=1

$(HYPERVISOR_AUDIT_TEST_BIN): hypervisor-audit-test
	@:

#  The boot bundle (include/boot_bundle_config.h): the hypervisor, the drivers and the services, each padded to a page, and a page of
#      zeros, so that what was in memory before is never taken for another.

BOOT_BUNDLE := $(BUILD_ROOT)/boot_bundle.bin
BOOT_BUNDLE_AUDIT_TEST := $(BUILD_ROOT)/boot_bundle_audit.bin
BOOT_BUNDLE_SIZE := $(shell sed -n 's/^#define BOOT_BUNDLE_SIZE \(0x[0-9A-Fa-f]*\).*/\1/p' include/boot_bundle_config.h)

define MAKE_BOOT_BUNDLE
	@rm -f $@ $@.partial
	for image in $(filter %.bin %.drv %.svc,$^); do cat $$image >> $@.partial && truncate -s %4096 $@.partial || exit 1; done
	truncate -s +4096 $@.partial
	@test $$(stat -c %s $@.partial) -le $$(($(BOOT_BUNDLE_SIZE))) || { echo "ERROR: the boot bundle is longer than BOOT_BUNDLE_SIZE"; exit 1; }
	mv $@.partial $@
endef

$(BOOT_BUNDLE): $(HYPERVISOR_BIN) $(BUNDLE_PROGRAM_FILES)
	$(MAKE_BOOT_BUNDLE)

$(BOOT_BUNDLE_AUDIT_TEST): $(HYPERVISOR_AUDIT_TEST_BIN) $(BUNDLE_PROGRAM_FILES)
	$(MAKE_BOOT_BUNDLE)

#  The supervisor starts only a signed kernel.  Its header is include/kernel_image_config.h's.

UNSIGNED_IMG := $(BUILD_ROOT)/kernel8_unsigned.img

SD_IMAGE := $(BUILD_ROOT)/sd.img
SD_BOOT_PARTITION := $(SD_IMAGE)@@$(SD_BOOT_PARTITION_OFFSET)

#  What the tests load from the card: hello.bin, the signed programs, and hypervisors to update to.  The unsigned one is for QEMU's suite
#      alone.  The three folders in tests/ are for the programs with rights to some of the files only.

ifneq ($(RELEASE),1)
TEST_FILES := $(USER_BIN) $(TEST_PROGRAM_FILES) $(HYPERVISOR_UPDATE_TEST_BIN) $(HYPERVISOR_UNSIGNED_BIN)

define COPY_TEST_FILES
	/bin/cp $(USER_BIN) $(IMAGE_DIR)/hello.bin
	/bin/cp $(HYPERVISOR_BIN) $(IMAGE_DIR)/hypervisor.bin
	/bin/cp $(HYPERVISOR_UPDATE_TEST_BIN) $(IMAGE_DIR)/hypervisor_v0_2.bin
	mkdir -p $(addprefix $(IMAGE_DIR)/tests/,read-only scoped-files not-for-programs)
	/bin/cp $(TEST_PROGRAM_FILES) $(IMAGE_DIR)/tests/.
	for folder in read-only scoped-files not-for-programs; do printf 'for test scopes\n' > $(IMAGE_DIR)/tests/$$folder/a-file.txt || exit 1; done
endef
endif

CARD_RESOURCES := $(filter-out %/README.MD,$(wildcard redistrib/*.*)) resources/config.txt resources/cmdline.txt

#  A failed step takes kernel8.img away, so that the next build fills the directory again.

.DELETE_ON_ERROR:

$(IMG): $(SIGNING_TOOL) $(SIGNING_KEY) $(SIGNING_STAMP)

$(IMG): $(ELF) $(DRIVER_FILES) $(SERVICE_FILES) $(BOOT_BUNDLE) $(SUPERVISOR_ELF) $(SUPERVISOR_BIN) $(HYPERVISOR_ELF) $(HYPERVISOR_BIN) $(TEST_FILES) \
        $(CARD_RESOURCES) $(wildcard $(WIFI_FIRMWARE_DIR)/brcmfmac43455-sdio.*)
	$(OBJCOPY) -O binary $(ELF) $(UNSIGNED_IMG)
	$(SIGN_IMAGE) --type kernel --image-version-at 0x08 --header-offset 0x40 $(UNSIGNED_IMG) $(BUILD_ROOT)/kernel8.img
	$(OBJCOPY) --only-keep-debug $(ELF) $(SYM)
	/bin/cp $(SUPERVISOR_ELF) $(HYPERVISOR_ELF) $(HYPERVISOR_BIN) $(BUILD_ROOT)/.
	rm -rf $(IMAGE_DIR)
	mkdir -p $(IMAGE_DIR)/drivers $(IMAGE_DIR)/services
	/bin/cp $(CARD_RESOURCES) $(SUPERVISOR_BIN) $(BOOT_BUNDLE) $(BUILD_ROOT)/kernel8.img $(IMAGE_DIR)/.
	/bin/cp $(DRIVER_FILES) $(IMAGE_DIR)/drivers/.
	/bin/cp $(SERVICE_FILES) $(IMAGE_DIR)/services/.
	if [ -f $(WIFI_FIRMWARE_DIR)/brcmfmac43455-sdio.bin ]; then \
		mkdir $(IMAGE_DIR)/firmware && /bin/cp $(WIFI_FIRMWARE_DIR)/brcmfmac43455-sdio.* $(IMAGE_DIR)/firmware/.; \
	fi
	$(COPY_TEST_FILES)
	/bin/cp resources/sd.img $(SD_IMAGE)
	mcopy -o -s -i $(SD_BOOT_PARTITION) $(IMAGE_DIR)/* ::/
	mcopy -o -i $(SD_BOOT_PARTITION) $(HYPERVISOR_BIN) $(filter %/hypervisor_unsigned.bin,$(TEST_FILES)) ::/

$(BUILD_ROOT)/crypto/%.o: $(CRYPTO_ROOT)/src/%.cpp $(CRYPTO_ROOT)/crypto.mk | checkdirs
	$(CC) $(CRYPTO_INCLUDES) $(INCLUDE_DIRS) $(CPP_FLAGS) $(CRYPTO_FLAGS) -mgeneral-regs-only -fstack-usage -MMD -MP -g3 -c $< -o $@

#  EL2 and EL3 have no libc to call, and no .bss.

.PHONY: check_crypto_self_contained
check_crypto_self_contained: $(CRYPTO_OBJ) $(DEPS_ROOT)/minimalcrypto/lib/aarch64/libminimalcrypto.a
	@$(LD) -r $(CRYPTO_OBJ) $(MINIMALCRYPTO_LIB) -o $(BUILD_ROOT)/crypto/all.elf
	@if $(OBJCOPY:objcopy=nm) $(BUILD_ROOT)/crypto/all.elf | grep -E ' [UbBdDC] '; then \
	    echo "ERROR: the signature check calls a library or has writable data (above)"; exit 1; \
	fi

#  The TCP/IP stack belongs in the network service: the kernel has minimaltcpip's addresses, names and text only.

$(ELF): $(OBJ) $(LINKER_SCRIPT) $(DEP_LIBS)
	$(LD) $(LDFLAGS) $(OBJ) $(LDLIBS) -g -T $(LINKER_SCRIPT) -o $(ELF)
	@if $(OBJCOPY:objcopy=nm) -C $(ELF) | grep -E ' T minimaltcpip::(network_stack::run_once|frame_|dhcp|tcp_connection_block::)'; then \
	    echo "ERROR: the TCP/IP stack is linked into the kernel (above)"; rm -f $(ELF); exit 1; \
	fi

#  $(@D) is <lib>/lib/aarch64, so the library's own Makefile is two levels up.  abspath removes the '..'s without
#      looking at the disk: lib/aarch64 doesn't exist until the library is first built.

.PHONY: FORCE deps deps_clean
FORCE:

#  The network stack is built with the kernel's limits, which the kernel's own objects see through -Ikernel/config.

$(DEPS_ROOT)/minimaltcpip/lib/aarch64/libminimaltcpip.a: DEP_LIB_ARGS := CONFIG_DIR=$(abspath kernel/config)

$(DEP_LIBS): FORCE
	$(MAKE) -C $(abspath $(@D)/../..) $(DEP_LIB_ARGS)

deps: $(DEP_LIBS)

#  'clean' leaves the libraries alone; this is the full-rebuild escape hatch.

deps_clean:
	@for lib in $(DEP_LIB_NAMES); do $(MAKE) -C $(DEPS_ROOT)/$$lib clean || exit 1; done

$(LINKER_SCRIPT): $(LINKER_SCRIPT_TEMPLATE) include/boot_bundle_config.h kernel/include/os_config.h kernel/include/os_memory_config.h
	$(CPREPROCESSOR) -Ikernel/include -Iinclude $(LINKER_SCRIPT_TEMPLATE) -o $(LINKER_SCRIPT)

define make-asm-goal
$(BUILD_ROOT)/$1/%.o: $(SRC_ROOT)/$1/%.S
	$(CC) $(INCLUDE_DIRS) $(ASM_FLAGS) -MMD -MP -g3 -c $$< -o $$@
endef

define make-c-goal
$(BUILD_ROOT)/$1/%.o: $(SRC_ROOT)/$1/%.c
	$(CC) $(INCLUDE_DIRS) $(C_FLAGS) -MMD -MP -g3 $(OPTIMIZATION_FLAGS) -c $$< -o $$@
endef

define make-cpp-goal
$(BUILD_ROOT)/$1/%.o: $(SRC_ROOT)/$1/%.cpp
	$(CC) $(INCLUDE_DIRS) $(CPP_FLAGS) -MMD -MP -g3 $(OPTIMIZATION_FLAGS) -c $$< -o $$@
endef


$(foreach bdir,$(ASM_DIRS), $(eval $(call make-asm-goal,$(bdir))))
$(foreach bdir,$(C_DIRS), $(eval $(call make-c-goal,$(bdir))))
$(foreach bdir,$(CPP_DIRS), $(eval $(call make-cpp-goal,$(bdir))))

#  Pull in auto-generated header dependencies so header edits trigger rebuilds.
-include $(DEPS)


checkdirs: $(BUILD_DIRS)

$(BUILD_DIRS):
	@mkdir -p $@

clean:
	@rm -rf $(BUILD_ROOT) $(IMAGE_DIR)
	@$(MAKE) -C $(HYPERVISOR_ROOT) clean
	@$(MAKE) -C $(SUPERVISOR_ROOT) clean
	@rm -rf doc/html

echo:
	@echo "Build Directories:      " $(BUILD_DIRS)
	@echo "ASM Source Directories: " $(ASM_SRC_DIRS)
	@echo "C Source Directories:   " $(C_SRC_DIRS)
	@echo "CPP Source Directories: " $(CPP_SRC_DIRS)
	@echo "ASM Files:              " $(ASM_SRC)
	@echo "C Files:                " $(C_SRC)
	@echo "CPP Files:              " $(CPP_SRC)
	@echo "Object Files:           " $(OBJ)


#
#       QEMU regression test
#

#  Each board runs the suite twice -- default (relaxed) alignment and
#  strict_align=1. RPi3 and RPi4 have materially
#  different reserved-memory topologies: RPi3's holes both sit at the top of
#  its 1GB, leaving one unbroken span, while RPi4's straddle the low-middle
#  and the top, splitting usable RAM. Only the RPi4 layout exercises the
#  fragmentation path.
#
#  A release has a short suite of its own: that it boots, its commands work and the tests are gone.

ifeq ($(RELEASE),1)
QEMU_REGRESSION_ARGS := --release
else
QEMU_REGRESSION_ARGS := --bundle-audit $(BOOT_BUNDLE_AUDIT_TEST)
QEMU_REGRESSION_FILES := $(BOOT_BUNDLE_AUDIT_TEST)
endif

qemu-regression-rpi3: all $(QEMU_REGRESSION_FILES)
	python3 $(QEMU_REGRESSION_SCRIPT) \
		--qemu $(QEMU) \
		--armstub $(BUILD_ROOT)/supervisor.elf \
		--kernel $(IMAGE_DIR)/kernel8.img \
		--bundle $(IMAGE_DIR)/boot_bundle.bin \
		$(QEMU_REGRESSION_ARGS) \
		--sdimage $(SD_IMAGE) \
		--machine $(QEMU_RPI3_MACHINE) \
		--dtb $(QEMU_RPI3_DTB)

qemu-regression-rpi4: all $(QEMU_REGRESSION_FILES)
	python3 $(QEMU_REGRESSION_SCRIPT) \
		--qemu $(QEMU) \
		--armstub $(BUILD_ROOT)/supervisor.elf \
		--kernel $(IMAGE_DIR)/kernel8.img \
		--bundle $(IMAGE_DIR)/boot_bundle.bin \
		$(QEMU_REGRESSION_ARGS) \
		--sdimage $(SD_IMAGE) \
		--machine $(QEMU_RPI4_MACHINE) \
		--memory $(QEMU_RPI4_MEMORY) \
		--dtb $(QEMU_RPI4_DTB)

qemu-regression: qemu-regression-rpi3 qemu-regression-rpi4

#  Interactive QEMU session: serial I/O on stdin/stdout, no display.
#  Override QEMU_RPI4_MACHINE/QEMU_RPI4_MEMORY or use qemu-rpi3 for RPi3.
#  Strict alignment: SA=1 to enable
QEMU_STRICT_ALIGN := $(if $(filter 1,$(SA)), strict_align=1,)

#  QEMU guest diagnostics: QD=1 to enable.  guest_errors surfaces bad MMIO passwords and
#      writes to unassigned addresses; unimp surfaces registers QEMU models but does not implement.
ifeq ($(QD),1)
QEMU_DEBUG := -d int,guest_errors,unimp
else
QEMU_DEBUG :=
endif

#  Machine-independent flags shared by qemu-rpi3 and qemu-rpi4.
QEMU_COMMON_FLAGS = \
	-kernel $(BUILD_ROOT)/supervisor.elf \
	-device loader,file=$(IMAGE_DIR)/kernel8.img,addr=0x80000,force-raw=on \
	-device loader,file=$(IMAGE_DIR)/boot_bundle.bin,addr=0x8000000,force-raw=on \
	-drive file=$(SD_IMAGE),if=sd,format=raw \
	-serial stdio \
	-display none \
	-no-reboot \
	$(QEMU_DEBUG) \
	-append "console=ttys0,57600 host=qemu devicetree=$(QEMU_DTB_ADDRESS)$(QEMU_STRICT_ALIGN)"

qemu-rpi3: all
	$(QEMU) -M $(QEMU_RPI3_MACHINE) $(QEMU_RPI3_CPU_FLAGS) $(call QEMU_DTB_FLAGS,$(QEMU_RPI3_DTB)) $(QEMU_COMMON_FLAGS)

qemu-rpi4: all
	$(QEMU) -M $(QEMU_RPI4_MACHINE) $(QEMU_RPI4_CPU_FLAGS) -m $(QEMU_RPI4_MEMORY) $(call QEMU_DTB_FLAGS,$(QEMU_RPI4_DTB)) $(QEMU_COMMON_FLAGS)


SOAK_COMMON_ARGS = \
		--duration-seconds $(SOAK_DURATION_SECONDS) \
		--min-interval-seconds $(SOAK_MIN_INTERVAL_SECONDS) \
		--max-interval-seconds $(SOAK_MAX_INTERVAL_SECONDS) \
		--progress-interval-seconds $(SOAK_PROGRESS_INTERVAL_SECONDS) \
		$(if $(SOAK_SEED),--seed $(SOAK_SEED),) \
		$(SOAK_EXTRA_ARGS)

qemu-cli-soak: all
	python3 $(CLI_SOAK_SCRIPT) \
		--qemu $(QEMU) \
		--armstub $(BUILD_ROOT)/supervisor.elf \
		--kernel $(IMAGE_DIR)/kernel8.img \
		--bundle $(IMAGE_DIR)/boot_bundle.bin \
		--sdimage $(SD_IMAGE) \
		--machine $(QEMU_RPI3_MACHINE) \
		$(SOAK_COMMON_ARGS)

#  Soaks a board already booted to the CLI, writing its whole console output to SOAK_LOG.  Does not build or
#      deploy: copy image/debug to the SD card first.  SOAK_EXTRA_ARGS=--wait-for-boot waits for a power-on instead.

hw-cli-soak:
	python3 $(CLI_SOAK_SCRIPT) \
		--serial $(SERIAL_PORT) \
		--baud $(SERIAL_BAUD) \
		--log $(SOAK_LOG) \
		$(SOAK_COMMON_ARGS)
