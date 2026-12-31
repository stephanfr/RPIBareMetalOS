# Copyright 2026 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

#
#  EL3 monitor / supervisor build.
#
#  Produces BOTH artifacts, every build:
#      image/supervisor.bin   the RPi firmware loads this raw blob at address 0
#      image/supervisor.elf   QEMU boots this with -kernel, and an ELF is what keeps
#                                  QEMU's is_linux flag clear, which is what starts the
#                                  cores at EL3 (hw/arm/boot.c:1238-1249)
#  They carry identical content - objcopy only strips the container.
#

#  Pulls in CC / LD / OBJCOPY / ASM_FLAGS / C_FLAGS / INCLUDE_DIRS, honouring TOOLS and
#  HOST_ARCH exactly as the kernel build does.  That file defines variables only - no
#  targets - so 'all' below remains the default goal.
include ../../Makefile.aarch64.mk

SRC_ROOT   := src
RELEASE_DIR := $(if $(filter 1,$(RELEASE)),/release)
BUILD_ROOT := build$(RELEASE_DIR)
IMAGE_DIR  := image$(RELEASE_DIR)

#  Sources shared with the kernel tree.  Assembled into both binaries from one file so the
#  board-specific logic cannot drift between the kernel and the monitor.
SHARED_SRC_ROOT := ../kernel/src/asm
SHARED_ASM_SRC  := $(SHARED_SRC_ROOT)/identify_board_type.S

ASM_DIRS := asm
C_DIRS   := c

ASM_SRC_DIRS := $(addprefix $(SRC_ROOT)/,$(ASM_DIRS))
C_SRC_DIRS   := $(addprefix $(SRC_ROOT)/,$(C_DIRS))

ASM_SRC := $(foreach sdir,$(ASM_SRC_DIRS),$(wildcard $(sdir)/*.S))
C_SRC   := $(foreach sdir,$(C_SRC_DIRS),$(wildcard $(sdir)/*.c))

ifeq ($(strip $(ASM_SRC)$(C_SRC)),)
$(error No supervisor sources found under $(ASM_SRC_DIRS) or $(C_SRC_DIRS))
endif

OBJ := $(patsubst $(SRC_ROOT)/asm/%.S,$(BUILD_ROOT)/asm/%.o,$(ASM_SRC)) \
       $(patsubst $(SRC_ROOT)/c/%.c,$(BUILD_ROOT)/c/%.o,$(C_SRC)) \
       $(patsubst $(SHARED_SRC_ROOT)/%.S,$(BUILD_ROOT)/shared/%.o,$(SHARED_ASM_SRC))

#  The boot check: a hypervisor or kernel that isn't signed by a key this build trusts doesn't start.
CRYPTO_ROOT := ../crypto
include $(CRYPTO_ROOT)/crypto.mk

OBJ += $(patsubst $(CRYPTO_ROOT)/src/%.cpp,$(BUILD_ROOT)/crypto/%.o,$(CRYPTO_SRC))

#  Auto-generated header dependency files (one .d per .o), same mechanism as the kernel:
#  -MMD emits them, the -include at the bottom pulls them back in so editing a header
#  rebuilds every object that includes it.
DEPS := $(OBJ:.o=.d)

BUILD_DIRS := $(BUILD_ROOT)/asm $(BUILD_ROOT)/c $(BUILD_ROOT)/crypto $(BUILD_ROOT)/shared $(IMAGE_DIR)

#  Rewritten only when the keys change, so choosing others recompiles.
KEYS_STAMP := $(BUILD_ROOT)/signing_keys
$(shell mkdir -p $(BUILD_ROOT); echo '$(RELEASE) $(SIGNING_KEYS)' | cmp -s - $(KEYS_STAMP) || echo '$(RELEASE) $(SIGNING_KEYS)' > $(KEYS_STAMP))

SIGNING_KEYS_HEADER := $(BUILD_ROOT)/signing_keys.h

#  supervisor/include first so the monitor's own headers win, then the kernel's include tree
#  for what is genuinely shared (cpu_part_nums.h, processor_cores.h), then INCLUDE_DIRS for
#  the toolchain headers that -nostdinc otherwise hides.
STUB_INCLUDES := -Iinclude -I../include -I$(CRYPTO_ROOT)/include -I$(BUILD_ROOT) $(INCLUDE_DIRS)

LINKER_SCRIPT_TEMPLATE := supervisor.template.ld
LINKER_SCRIPT          := $(BUILD_ROOT)/supervisor.ld

ELF := $(IMAGE_DIR)/supervisor.elf
BIN := $(IMAGE_DIR)/supervisor.bin

SUPERVISOR_LD_FLAGS := -nostdlib --no-warn-rwx-segments

.PHONY: all clean echo FORCE

all: $(BIN)

#  Order-only prerequisites, so a parallel make cannot compile before mkdir.
$(BUILD_DIRS):
	@mkdir -p $@

#  -x assembler-with-cpp so the monitor can use the project's headers and #defines.
#      Invoking 'as' directly runs no preprocessor at all.
$(BUILD_ROOT)/asm/%.o: $(SRC_ROOT)/asm/%.S | $(BUILD_DIRS)
	$(CC) -x assembler-with-cpp $(STUB_INCLUDES) $(ASM_FLAGS) -MMD -MP -g3 -c $< -o $@

$(BUILD_ROOT)/shared/%.o: $(SHARED_SRC_ROOT)/%.S | $(BUILD_DIRS)
	$(CC) -x assembler-with-cpp $(STUB_INCLUDES) $(ASM_FLAGS) -MMD -MP -g3 -c $< -o $@

$(SIGNING_KEYS_HEADER): $(SIGNING_TOOL) $(KEYS_STAMP) $(foreach key,$(SIGNING_KEYS),$(lastword $(subst :, ,$(key)))) | $(BUILD_DIRS)
	$(MAKE_SIGNING_KEYS_HEADER) > $@.partial
	mv $@.partial $@

$(BUILD_ROOT)/crypto/%.o: $(CRYPTO_ROOT)/src/%.cpp $(CRYPTO_ROOT)/crypto.mk | $(BUILD_DIRS)
	$(CC) $(CRYPTO_INCLUDES) $(INCLUDE_DIRS) $(CPP_FLAGS) -mgeneral-regs-only $(CRYPTO_FLAGS) -fstack-usage -MMD -MP -g3 -c $< -o $@

$(BUILD_ROOT)/c/%.o: $(SRC_ROOT)/c/%.c $(SIGNING_KEYS_HEADER) | $(BUILD_DIRS)
	$(CC) $(STUB_INCLUDES) $(C_FLAGS) -mgeneral-regs-only -fstack-usage -MMD -MP -g3 -Og -c $< -o $@	#  EL3 doesn't save the kernel's FP/SIMD registers

$(MINIMALCRYPTO_LIB): FORCE
	$(BUILD_MINIMALCRYPTO)

$(LINKER_SCRIPT): $(LINKER_SCRIPT_TEMPLATE) include/supervisor_config.h | $(BUILD_DIRS)
	$(CPREPROCESSOR) -P -Iinclude -I../include $< -o $@

$(ELF): $(OBJ) $(MINIMALCRYPTO_LIB) $(LINKER_SCRIPT) | $(BUILD_DIRS)
	$(LD) $(SUPERVISOR_LD_FLAGS) -T $(LINKER_SCRIPT) -o $@ $(OBJ) $(MINIMALCRYPTO_LIB)

$(BIN): $(ELF)
	$(OBJCOPY) -O binary $< $@

clean:
	@rm -rf $(BUILD_ROOT) $(IMAGE_DIR)

echo:
	@echo "ASM Files:    " $(ASM_SRC)
	@echo "C Files:      " $(C_SRC)
	@echo "Shared Files: " $(SHARED_ASM_SRC)
	@echo "Object Files: " $(OBJ)

-include $(DEPS)
