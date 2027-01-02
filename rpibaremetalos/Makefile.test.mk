# Copyright 2023 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

include ../Makefile.native.mk

ifneq ($(wildcard /opt/cpputest/include/CppUTest/TestHarness.h),)
CPPUTEST_PATH := /opt/cpputest
endif

SRC_ROOT := kernel/src
CPP_TEST_SRC_ROOT := test/src
TEST_BUILD_ROOT := test/build
COVERAGE_BUILD_ROOT := test/coverage
SIGNING_FIXTURE_DIR := $(TEST_BUILD_ROOT)/generated
OBJ_DIR := test/build
TEST_OBJ_DIR := test/build

CPP_TEST_SRC_DIRS := test/src

C_SRC   :=
CPP_SRC :=  kernel/src/c/cli/command_parser.cpp \
			kernel/src/c/platform/console_setting.cpp \
			kernel/src/c/platform/device_tree.cpp \
			kernel/src/c/devices/user_device_registry.cpp \
			kernel/src/c/devices/wifi_join.cpp \
			kernel/src/c/devices/wifi_scan.cpp \
			kernel/src/c/platform/platform_sw_rngs.cpp \
			kernel/src/c/services/boot_bundle.cpp \
			kernel/src/c/services/program_file.cpp \
			kernel/src/c/services/record_entries.cpp \
			kernel/src/c/services/os_entity_registry.cpp \
			kernel/src/c/services/murmur_hash.cpp \
			kernel/src/c/services/stats_db/registered_statistic.cpp \
			kernel/src/c/services/stats_db/stats_db.cpp \
			kernel/src/c/services/stats_db/user_statistics.cpp \
			kernel/src/c/services/uuid.cpp \
			kernel/src/c/task/channel_registry.cpp \
			kernel/src/c/task/channel_scopes.cpp \
			kernel/src/c/utility/regex.cpp

CPP_TEST_SRC := $(foreach sdir,$(CPP_TEST_SRC_DIRS),$(wildcard $(sdir)/*.cpp))

#  Pure-logic hypervisor sources: no EL2 code, so they compile natively for the hypervisor_*_test.cpp tests.
HYP_SRC_ROOT := hypervisor/src/c
HYP_C_SRC    := $(HYP_SRC_ROOT)/hypervisor_state.c $(HYP_SRC_ROOT)/hypervisor_support.c $(HYP_SRC_ROOT)/hypervisor_hvc.c \
                $(HYP_SRC_ROOT)/hypervisor_image.c $(HYP_SRC_ROOT)/stage2.c \
                $(HYP_SRC_ROOT)/hypervisor_memory.c $(HYP_SRC_ROOT)/hypervisor_abort.c $(HYP_SRC_ROOT)/hypervisor_mmio.c \
                $(HYP_SRC_ROOT)/hypervisor_mailbox.c

CRYPTO_ROOT := crypto
include $(CRYPTO_ROOT)/crypto.mk

TEST_BUILD_DIRS := $(patsubst $(SRC_ROOT)/c/%,$(TEST_BUILD_ROOT)/c/%,$(sort $(patsubst %/,%,$(dir $(CPP_SRC))) $(patsubst %/,%,$(dir $(C_SRC))) ))
TEST_BUILD_DIRS += $(patsubst $(CPP_TEST_SRC_ROOT)%,$(TEST_BUILD_ROOT)%, $(CPP_TEST_SRC_DIRS))
TEST_BUILD_DIRS += $(TEST_BUILD_ROOT)/hypervisor $(TEST_BUILD_ROOT)/crypto

OBJ := $(patsubst $(SRC_ROOT)/c/%.c,$(TEST_BUILD_ROOT)/c/%.o,$(C_SRC)) $(patsubst $(SRC_ROOT)/c/%.cpp,$(TEST_BUILD_ROOT)/c/%.o,$(CPP_SRC))
OBJ += $(patsubst $(HYP_SRC_ROOT)/%.c,$(TEST_BUILD_ROOT)/hypervisor/%.o,$(HYP_C_SRC))
OBJ += $(patsubst $(CRYPTO_ROOT)/src/%.cpp,$(TEST_BUILD_ROOT)/crypto/%.o,$(CRYPTO_SRC))
TEST_OBJ := $(patsubst $(CPP_TEST_SRC_ROOT)/%.cpp,$(TEST_BUILD_ROOT)/%.o,$(CPP_TEST_SRC))

TEST_EXE := $(TEST_OBJ_DIR)/cpputest_main.exe

INCLUDE_DIRS := -I../deps/minimalcrypto/include -Iuserland/library -Iuserland/runtime -Ikernel/config -Ikernel/include -Iinclude -Ihypervisor/include -I$(CRYPTO_ROOT)/include -I$(SIGNING_FIXTURE_DIR) -I../deps/minimaltcpip/include -I../deps/fat32filesystem/include -I../deps/minimalstdio/include -I../deps/minimalclib/include -I../deps/minimalstdlib/include $(INCLUDE_DIRS) -I$(CPPUTEST_PATH)/include -Iinclude/uapi
LDFLAGS += -L../deps/minimalcrypto/lib/$(NATIVE_BUILD_DIR) -L../deps/minimaltcpip/lib/$(NATIVE_BUILD_DIR) -L../deps/fat32filesystem/lib/$(NATIVE_BUILD_DIR) -L../deps/minimalclib/lib/$(NATIVE_BUILD_DIR) -L../deps/minimalstdio/lib/$(NATIVE_BUILD_DIR) -L../deps/minimalstdlib/lib/$(NATIVE_BUILD_DIR) -L$(CPPUTEST_PATH)/lib
LDLIBS = -lCppUTest -lCppUTestExt -lfat32filesystem -lminimaltcpip -lminimalcrypto -lminimalclib -lminimalstdio -lminimalstdlib -lpthread

CDEFINES += -D__NO_LOGGING__ -DWITH_TESTS

#
#	Test target follows
#
#	This looks a bit complex but the foreach loop and the make-... macros serve to create targets for each c or cpp source
# 		file in the C_SRC or CPP_SRC list.
#

test-local: clean checkdirs $(TEST_EXE)

test: test-local

#  These two libraries are built here, as the kernel build does for its archives: the tests link the native ones, the
#      network stack's built with the kernel's limits.

MINIMALTCPIP_NATIVE_LIB := ../deps/minimaltcpip/lib/$(NATIVE_BUILD_DIR)/libminimaltcpip.a
MINIMALCRYPTO_NATIVE_LIB := ../deps/minimalcrypto/lib/$(NATIVE_BUILD_DIR)/libminimalcrypto.a

.PHONY: FORCE
FORCE:

$(MINIMALTCPIP_NATIVE_LIB): FORCE
	$(MAKE) -C ../deps/minimaltcpip native CONFIG_DIR=$(abspath kernel/config)

$(MINIMALCRYPTO_NATIVE_LIB): FORCE
	$(MAKE) -C ../deps/minimalcrypto native

$(TEST_EXE) : $(TEST_OBJ) $(OBJ) $(MINIMALTCPIP_NATIVE_LIB) $(MINIMALCRYPTO_NATIVE_LIB)
	$(LD) $(OBJ) $(TEST_OBJ) $(LDFLAGS) $(LDLIBS) $(TEST_LIB) -o $(TEST_EXE)
	./$(TEST_EXE)


define make-c-goal
$1: $2
	$(CC) $(INCLUDE_DIRS) $(C_FLAGS) $(TEST_C_FLAGS) $(TEST_OPTIMIZATION_FLAGS) $(CDEFINES) -c $$< -o $$@
endef

define make-cpp-goal
$1: $2
	$(CC) $(INCLUDE_DIRS) $(CPP_FLAGS) $(TEST_CPP_FLAGS) $(TEST_OPTIMIZATION_FLAGS) $(CDEFINES) -c $$< -o $$@
endef

$(foreach file,$(C_SRC), $(eval $(call make-c-goal,$(patsubst $(SRC_ROOT)/c/%.c,$(TEST_BUILD_ROOT)/c/%.o,$(file)),$(file))))
$(foreach file,$(CPP_SRC), $(eval $(call make-cpp-goal,$(patsubst $(SRC_ROOT)/c/%.cpp,$(TEST_BUILD_ROOT)/c/%.o,$(file)),$(file))))
$(foreach file,$(HYP_C_SRC), $(eval $(call make-c-goal,$(patsubst $(HYP_SRC_ROOT)/%.c,$(TEST_BUILD_ROOT)/hypervisor/%.o,$(file)),$(file))))
$(foreach file,$(CRYPTO_SRC), $(eval $(call make-cpp-goal,$(patsubst $(CRYPTO_ROOT)/src/%.cpp,$(TEST_BUILD_ROOT)/crypto/%.o,$(file)),$(file))))

$(foreach file,$(CPP_TEST_SRC), $(eval $(call make-cpp-goal,$(patsubst $(CPP_TEST_SRC_ROOT)/%.cpp,$(TEST_BUILD_ROOT)/%.o,$(file)),$(file))))


#  The tests check an image the signing tool signs here, and the hypervisor's own check trusts the test key.

$(SIGNING_FIXTURE_DIR)/signed_image_fixture.h: test/tools/make_signed_image_fixture.py $(SIGNING_TOOL) $(TEST_SIGNING_KEY)
	@mkdir -p $(@D)
	python3 $< $(SIGNING_TOOL) $(TEST_SIGNING_KEY) $@

$(SIGNING_FIXTURE_DIR)/signing_keys.h: $(SIGNING_TOOL) $(TEST_SIGNING_KEY)
	@mkdir -p $(@D)
	python3 $(SIGNING_TOOL) keys --test-key $(TEST_SIGNING_KEY) 1:$(TEST_SIGNING_KEY) > $@

#  The records as the kernel's build makes them, by a tool that is tested first: the sd-card driver's ahead of 100 bytes in place of an
#      image and signed, and every program's by itself.

RECORD_TOOL := userland/tools/program_record.py
PROGRAM_RECORDS := $(wildcard userland/drivers/records/*.record userland/services/records/*.record userland/apps/records/*.record)

$(SIGNING_FIXTURE_DIR)/program_record_tool.tested: test/tools/program_record_test.py $(RECORD_TOOL) $(wildcard include/uapi/*.h)
	@mkdir -p $(@D)
	python3 $<
	@touch $@

$(SIGNING_FIXTURE_DIR)/program_file_fixture.h: test/tools/make_program_file_fixture.py userland/drivers/records/sd_card.record \
                                              userland/drivers/records/test_late.record \
                                              $(SIGNING_FIXTURE_DIR)/program_record_tool.tested $(SIGNING_TOOL) $(TEST_SIGNING_KEY)
	python3 $(RECORD_TOOL) make --uapi include/uapi userland/drivers/records/sd_card.record $(@D)/sd_card_record.bin
	python3 $(RECORD_TOOL) make --uapi include/uapi userland/drivers/records/test_late.record $(@D)/test_late_record.bin
	python3 $< $(SIGNING_TOOL) $(TEST_SIGNING_KEY) $(@D)/sd_card_record.bin $(@D)/test_late_record.bin $@

$(SIGNING_FIXTURE_DIR)/program_records_fixture.h: test/tools/make_program_records_fixture.py $(PROGRAM_RECORDS) \
                                                 $(SIGNING_FIXTURE_DIR)/program_record_tool.tested
	python3 $< $(RECORD_TOOL) include/uapi $@ $(PROGRAM_RECORDS)

$(foreach root,$(TEST_BUILD_ROOT) $(COVERAGE_BUILD_ROOT),$(root)/program_file_test.o): $(SIGNING_FIXTURE_DIR)/program_file_fixture.h $(SIGNING_FIXTURE_DIR)/signing_keys.h
$(foreach root,$(TEST_BUILD_ROOT) $(COVERAGE_BUILD_ROOT),$(root)/program_records_test.o): $(SIGNING_FIXTURE_DIR)/program_records_fixture.h

$(foreach root,$(TEST_BUILD_ROOT) $(COVERAGE_BUILD_ROOT),$(addprefix $(root)/,signed_image_test.o hypervisor_image_test.o hypervisor/hypervisor_image.o)): $(SIGNING_FIXTURE_DIR)/signed_image_fixture.h $(SIGNING_FIXTURE_DIR)/signing_keys.h

#
#	Test coverage target follows
#
#	As with the test target, this section of the makefile generates targets for each C or CPP source file with the
#		coverage complier switches included.
#

COVERAGE_OBJ_DIR := test/coverage

COVERAGE_BUILD_DIRS := $(patsubst $(SRC_ROOT)/c/%,$(COVERAGE_BUILD_ROOT)/c/%,$(sort $(patsubst %/,%,$(dir $(CPP_SRC))) $(patsubst %/,%,$(dir $(C_SRC))) ))
COVERAGE_BUILD_DIRS += $(patsubst $(CPP_TEST_SRC_ROOT)%,$(COVERAGE_BUILD_ROOT)%, $(CPP_TEST_SRC_DIRS))
COVERAGE_BUILD_DIRS += $(COVERAGE_BUILD_ROOT)/hypervisor $(COVERAGE_BUILD_ROOT)/crypto

COVERAGE_OBJ := $(patsubst $(SRC_ROOT)/c/%.c,$(COVERAGE_BUILD_ROOT)/c/%.o,$(C_SRC)) $(patsubst $(SRC_ROOT)/c/%.cpp,$(COVERAGE_BUILD_ROOT)/c/%.o,$(CPP_SRC))
COVERAGE_OBJ += $(patsubst $(HYP_SRC_ROOT)/%.c,$(COVERAGE_BUILD_ROOT)/hypervisor/%.o,$(HYP_C_SRC))
COVERAGE_OBJ += $(patsubst $(CRYPTO_ROOT)/src/%.cpp,$(COVERAGE_BUILD_ROOT)/crypto/%.o,$(CRYPTO_SRC))
COVERAGE_TEST_OBJ := $(patsubst $(CPP_TEST_SRC_ROOT)/%.cpp,$(COVERAGE_BUILD_ROOT)/%.o,$(CPP_TEST_SRC))

COVERAGE_EXE := $(COVERAGE_OBJ_DIR)/coverage.exe


test-coverage : clean checkdirs $(COVERAGE_EXE)
	cd $(COVERAGE_OBJ_DIR)
	lcov --branch-coverage --capture --directory . --output-file $(COVERAGE_OBJ_DIR)/test_coverage.info --ignore-errors mismatch
	lcov --branch-coverage --remove $(COVERAGE_OBJ_DIR)/test_coverage.info '/usr/include/*' '$(CPPUTEST_PATH)/*' --ignore-errors unused --output-file $(COVERAGE_OBJ_DIR)/test_coverage_filtered.info
	genhtml $(COVERAGE_OBJ_DIR)/test_coverage_filtered.info --output-directory $(COVERAGE_OBJ_DIR)/coverage_report

$(COVERAGE_EXE) : $(COVERAGE_TEST_OBJ) $(COVERAGE_OBJ) $(MINIMALTCPIP_NATIVE_LIB) $(MINIMALCRYPTO_NATIVE_LIB)
	$(LD) $(COVERAGE_OBJ) $(COVERAGE_TEST_OBJ) $(LDFLAGS) $(LDLIBS) $(TEST_LIB) -lgcov -o $(COVERAGE_EXE)
	./$(COVERAGE_EXE)


define make-coverage-c-goal
$1: $2
	$(CC) $(INCLUDE_DIRS) $(C_FLAGS) $(COVERAGE_OPTIMIZATION_FLAGS) $(CDEFINES) $(COVERAGE_C_FLAGS) -c $$< -o $$@
endef

define make-coverage-cpp-goal
$1: $2
	$(CC) $(INCLUDE_DIRS) $(CPP_FLAGS) $(TEST_CPP_FLAGS) $(COVERAGE_OPTIMIZATION_FLAGS) $(CDEFINES) $(COVERAGE_CPP_FLAGS) -c $$< -o $$@
endef

$(foreach file,$(C_SRC), $(eval $(call make-coverage-c-goal,$(patsubst $(SRC_ROOT)/c/%.c,$(COVERAGE_BUILD_ROOT)/c/%.o,$(file)),$(file))))
$(foreach file,$(CPP_SRC), $(eval $(call make-coverage-cpp-goal,$(patsubst $(SRC_ROOT)/c/%.cpp,$(COVERAGE_BUILD_ROOT)/c/%.o,$(file)),$(file))))
$(foreach file,$(HYP_C_SRC), $(eval $(call make-coverage-c-goal,$(patsubst $(HYP_SRC_ROOT)/%.c,$(COVERAGE_BUILD_ROOT)/hypervisor/%.o,$(file)),$(file))))
$(foreach file,$(CRYPTO_SRC), $(eval $(call make-coverage-cpp-goal,$(patsubst $(CRYPTO_ROOT)/src/%.cpp,$(COVERAGE_BUILD_ROOT)/crypto/%.o,$(file)),$(file))))

$(foreach file,$(CPP_TEST_SRC), $(eval $(call make-coverage-cpp-goal,$(patsubst $(CPP_TEST_SRC_ROOT)/%.cpp,$(COVERAGE_BUILD_ROOT)/%.o,$(file)),$(file))))


#
#	Other directpry maintenance and diagnostic targets
# 

checkdirs: $(TEST_BUILD_DIRS) $(COVERAGE_BUILD_DIRS)

$(TEST_BUILD_DIRS):
	@mkdir -p $@

$(COVERAGE_BUILD_DIRS):
	@mkdir -p $@

clean:
	@rm -rf $(TEST_BUILD_ROOT)
	@rm -rf $(COVERAGE_BUILD_ROOT)

echo:
	@echo "Build Directories:      			" $(TEST_BUILD_DIRS)
	@echo "C Files:                			" $(C_SRC)
	@echo "CPP Files:              			" $(CPP_SRC)
	@echo "Object Files:           			" $(OBJ)
	@echo "CPP Test Source Directories:     " $(CPP_TEST_SRC_DIRS)
	@echo "CPP Test Files:         			" $(CPP_TEST_SRC)
	@echo "CPP Test Object Files:  			" $(TEST_OBJ)
	@echo "Coverage Build Directories:		" $(COVERAGE_BUILD_DIRS)
	@echo "Coverage Test Files:				" $(COVERAGE_TEST_OBJ)


