# Copyright 2026 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

#
#  EL2 hypervisor build.
#
#  Produces image/hypervisor.bin, which goes into the boot bundle, from which the supervisor copies it to
#      HYPERVISOR_LOAD_ADDRESS, and image/hypervisor.elf for GDB (add-symbol-file; it is linked at its
#      real physical address, so no offset is needed).
#
#  Built independently of the kernel: 'make' here, or 'make hypervisor' in the kernel tree, rebuilds only this.
#      HYP_EXTRA_FLAGS reaches every compile, so  make HYP_EXTRA_FLAGS=-DHYPERVISOR_VERSION_MINOR=2  produces a
#      test build with a different version.
#

include ../../Makefile.aarch64.mk

SRC_ROOT   := src
RELEASE_DIR := $(if $(filter 1,$(RELEASE)),/release)
BUILD_ROOT := build$(RELEASE_DIR)
IMAGE_DIR  := image$(RELEASE_DIR)

ASM_SRC := $(wildcard $(SRC_ROOT)/asm/*.S)
C_SRC   := $(wildcard $(SRC_ROOT)/c/*.c)

OBJ := $(patsubst $(SRC_ROOT)/asm/%.S,$(BUILD_ROOT)/asm/%.o,$(ASM_SRC)) \
       $(patsubst $(SRC_ROOT)/c/%.c,$(BUILD_ROOT)/c/%.o,$(C_SRC))

#  A live update takes only an image signed by a key the running hypervisor trusts.

CRYPTO_ROOT := ../crypto
include $(CRYPTO_ROOT)/crypto.mk

OBJ += $(patsubst $(CRYPTO_ROOT)/src/%.cpp,$(BUILD_ROOT)/crypto/%.o,$(CRYPTO_SRC))

DEPS := $(OBJ:.o=.d)

BUILD_DIRS := $(BUILD_ROOT)/asm $(BUILD_ROOT)/c $(BUILD_ROOT)/crypto $(IMAGE_DIR)

HYP_EXTRA_FLAGS ?=

#  STAGE2_AUDIT, which lets blocked device pages through, for bringing up a board.  Never in a build to ship.
HYP_ALLOW_STAGE2_AUDIT ?= 0

ifeq ($(RELEASE)$(HYP_ALLOW_STAGE2_AUDIT),11)
$(error RELEASE=1 refuses HYP_ALLOW_STAGE2_AUDIT=1)
endif

#  Separate from HYP_EXTRA_FLAGS, which a command-line assignment replaces whole.
HYP_DEFINES := $(HYP_EXTRA_FLAGS) $(if $(RELEASE_DIR),,-DWITH_TESTS)

ifeq ($(HYP_ALLOW_STAGE2_AUDIT),1)
    HYP_DEFINES += -DHYP_ALLOW_STAGE2_AUDIT
endif

#  Rewritten only when the defines or the keys change, so switching between a normal and a test build recompiles.
BUILD_CHOICES := $(HYP_DEFINES) $(RELEASE) $(SIGNING_KEYS) $(SIGNING_KEY_ID) $(SIGNING_KEY)
FLAGS_STAMP := $(BUILD_ROOT)/hyp_extra_flags
$(shell mkdir -p $(BUILD_ROOT); echo '$(BUILD_CHOICES)' | cmp -s - $(FLAGS_STAMP) || echo '$(BUILD_CHOICES)' > $(FLAGS_STAMP))

HYP_INCLUDES := -Iinclude -I../include -I$(CRYPTO_ROOT)/include -I$(BUILD_ROOT) $(INCLUDE_DIRS)

#  EL2 is freestanding: no FP/SIMD (EL2 doesn't save the kernel's), and no loop-to-memset/memcpy
#      transformations, whose library calls would not resolve.
HYP_C_FLAGS := $(C_FLAGS) -mgeneral-regs-only -fno-builtin -fno-tree-loop-distribute-patterns -O2

LINKER_SCRIPT_TEMPLATE := hypervisor.template.ld
LINKER_SCRIPT          := $(BUILD_ROOT)/hypervisor.ld

ELF := $(IMAGE_DIR)/hypervisor.elf
BIN := $(IMAGE_DIR)/hypervisor.bin
UNSIGNED_BIN := $(IMAGE_DIR)/hypervisor_unsigned.bin

SIGNING_KEYS_HEADER := $(BUILD_ROOT)/signing_keys.h
SIGN_HYPERVISOR = $(SIGN_IMAGE) --image-version-at 0x18 --header-offset 0x40

#  For `test hypervisor`: one image PREPARE takes, one below the minimum version and one signed as a kernel.
UPDATE_TEST_IMAGES := $(IMAGE_DIR)/update_test_valid.bin $(IMAGE_DIR)/update_test_old.bin $(IMAGE_DIR)/update_test_kernel.bin

NM := $(GCC_AARCH64_BARE_METAL_TOOLS_PATH)aarch64-none-elf-nm

HYPERVISOR_LD_FLAGS := -nostdlib --no-warn-rwx-segments

.PHONY: all clean echo check_self_contained FORCE

all: $(BIN) $(if $(RELEASE_DIR),,$(UPDATE_TEST_IMAGES)) check_self_contained

$(BUILD_DIRS):
	@mkdir -p $@

$(BUILD_ROOT)/asm/%.o: $(SRC_ROOT)/asm/%.S $(FLAGS_STAMP) | $(BUILD_DIRS)
	$(CC) -x assembler-with-cpp $(HYP_INCLUDES) $(ASM_FLAGS) $(HYP_DEFINES) -MMD -MP -g3 -c $< -o $@

$(SIGNING_KEYS_HEADER): $(SIGNING_TOOL) $(FLAGS_STAMP) $(foreach key,$(SIGNING_KEYS),$(lastword $(subst :, ,$(key)))) | $(BUILD_DIRS)
	$(MAKE_SIGNING_KEYS_HEADER) > $@.partial
	mv $@.partial $@

$(BUILD_ROOT)/crypto/%.o: $(CRYPTO_ROOT)/src/%.cpp $(CRYPTO_ROOT)/crypto.mk $(FLAGS_STAMP) | $(BUILD_DIRS)
	$(CC) $(CRYPTO_INCLUDES) $(INCLUDE_DIRS) $(CPP_FLAGS) -mgeneral-regs-only $(CRYPTO_FLAGS) -fstack-usage -MMD -MP -g3 -c $< -o $@

$(BUILD_ROOT)/c/%.o: $(SRC_ROOT)/c/%.c $(FLAGS_STAMP) $(SIGNING_KEYS_HEADER) | $(BUILD_DIRS)
	$(CC) $(HYP_INCLUDES) $(HYP_C_FLAGS) $(HYP_DEFINES) -fstack-usage -MMD -MP -g3 -c $< -o $@

$(MINIMALCRYPTO_LIB): FORCE
	$(BUILD_MINIMALCRYPTO)

$(LINKER_SCRIPT): $(LINKER_SCRIPT_TEMPLATE) ../include/hypervisor_config.h $(FLAGS_STAMP) | $(BUILD_DIRS)
	$(CPREPROCESSOR) -P -Iinclude -I../include $(HYP_DEFINES) $< -o $@

$(ELF): $(OBJ) $(MINIMALCRYPTO_LIB) $(LINKER_SCRIPT) | $(BUILD_DIRS)
	$(LD) $(HYPERVISOR_LD_FLAGS) -T $(LINKER_SCRIPT) -o $@ $(OBJ) $(MINIMALCRYPTO_LIB)

$(UNSIGNED_BIN): $(ELF)
	$(OBJCOPY) -O binary $< $@

$(BIN): $(UNSIGNED_BIN) $(SIGNING_TOOL) $(SIGNING_KEY) $(FLAGS_STAMP)
	$(SIGN_HYPERVISOR) --type hypervisor $< $@

$(BUILD_ROOT)/update_test_image_%.bin: test/update_test_image.S ../include/hypervisor_config.h $(CRYPTO_HEADERS) $(FLAGS_STAMP) | $(BUILD_DIRS)
	$(CC) -x assembler-with-cpp $(HYP_INCLUDES) $(ASM_FLAGS) -DUPDATE_TEST_IMAGE_VERSION=$* -c $< -o $(@:.bin=.o)
	$(OBJCOPY) -O binary $(@:.bin=.o) $@

$(IMAGE_DIR)/update_test_valid.bin: $(BUILD_ROOT)/update_test_image_1.bin $(SIGNING_TOOL) $(SIGNING_KEY)
	$(SIGN_HYPERVISOR) --type hypervisor $< $@

$(IMAGE_DIR)/update_test_old.bin: $(BUILD_ROOT)/update_test_image_0.bin $(SIGNING_TOOL) $(SIGNING_KEY)
	$(SIGN_HYPERVISOR) --type hypervisor $< $@

$(IMAGE_DIR)/update_test_kernel.bin: $(BUILD_ROOT)/update_test_image_1.bin $(SIGNING_TOOL) $(SIGNING_KEY)
	$(SIGN_HYPERVISOR) --type kernel $< $@

#  A separate link, so the hypervisor can never call kernel code: any undefined symbol is an error.
check_self_contained: $(ELF)
	@if [ -n "$$($(NM) -u $(ELF))" ]; then \
	    echo "ERROR: hypervisor references undefined symbols:"; $(NM) -u $(ELF); exit 1; \
	fi

clean:
	@rm -rf $(BUILD_ROOT) $(IMAGE_DIR)

echo:
	@echo "ASM Files:    " $(ASM_SRC)
	@echo "C Files:      " $(C_SRC)
	@echo "Object Files: " $(OBJ)

-include $(DEPS)
