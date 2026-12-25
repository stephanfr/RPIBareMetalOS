# Copyright 2026 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

include Makefile.toolchain.native.mk

ifneq ($(wildcard /opt/cpputest/include/CppUTest/TestHarness.h),)
CPPUTEST_PATH := /opt/cpputest
endif

MINIMALCLIB_DIR ?= ../minimalclib
MINIMALSTDLIB_DIR ?= ../minimalstdlib

SRC_ROOT := src
CPP_TEST_SRC_ROOT := test/src

#  Each way of building the tests has a directory of its own.

TEST_BUILD_ROOT ?= test/build/plain

CPP_SRC := $(wildcard $(SRC_ROOT)/*.cpp)
CPP_TEST_SRC := $(wildcard $(CPP_TEST_SRC_ROOT)/*.cpp)

OBJ := $(patsubst $(SRC_ROOT)/%.cpp,$(TEST_BUILD_ROOT)/src/%.o,$(CPP_SRC))
TEST_OBJ := $(patsubst $(CPP_TEST_SRC_ROOT)/%.cpp,$(TEST_BUILD_ROOT)/%.o,$(CPP_TEST_SRC))

TEST_EXE := $(TEST_BUILD_ROOT)/cpputest_main.exe

LIBRARY_INCLUDES := -Iinclude -I$(MINIMALCLIB_DIR)/include -I$(MINIMALSTDLIB_DIR)/include
SYSTEM_INCLUDES := $(INCLUDE_DIRS)
INCLUDE_DIRS := $(LIBRARY_INCLUDES) $(SYSTEM_INCLUDES) -I$(CPPUTEST_PATH)/include
LDFLAGS += -L$(CPPUTEST_PATH)/lib
LDLIBS = -lCppUTest -lCppUTestExt

#  The tests, with the bounds field25519.h relies on checked at every step.

LIMB_CHECKS := -DMINIMALCRYPTO_CHECK_LIMBS

.PHONY: test run compile-checks clean

test: run compile-checks

run: $(TEST_EXE)
	./$(TEST_EXE)

$(TEST_EXE): $(TEST_OBJ) $(OBJ)
	$(LD) $(OBJ) $(TEST_OBJ) $(LDFLAGS) $(LDLIBS) -o $(TEST_EXE)

$(TEST_BUILD_ROOT)/src/%.o: $(SRC_ROOT)/%.cpp
	@mkdir -p $(dir $@)
	$(CC) $(INCLUDE_DIRS) $(CPP_FLAGS) $(LIMB_CHECKS) $(TEST_CPP_FLAGS) $(TEST_OPTIMIZATION_FLAGS) -MMD -MP -c $< -o $@

$(TEST_BUILD_ROOT)/%.o: $(CPP_TEST_SRC_ROOT)/%.cpp
	@mkdir -p $(dir $@)
	$(CC) $(INCLUDE_DIRS) $(CPP_FLAGS) $(TEST_CPP_FLAGS) $(TEST_OPTIMIZATION_FLAGS) -MMD -MP -c $< -o $@

-include $(OBJ:.o=.d) $(TEST_OBJ:.o=.d)

#  Code that must not compile, checked with minimalstdlib's script.

compile-checks:
	@$(MINIMALSTDLIB_DIR)/test/compile_checks/run_compile_checks.sh test/compile_checks/misuse.cpp $(CC) $(INCLUDE_DIRS) $(CPP_FLAGS) -Werror=unused-result

clean:
	@rm -rf test/build

.PHONY: coverage asan soak

VARIANT = $(MAKE) -f Makefile.test.mk run TEST_BUILD_ROOT=test/build/$@

coverage:
	@rm -rf test/build/coverage
	+@$(VARIANT) TEST_CPP_FLAGS='$(COVERAGE_CPP_FLAGS)' TEST_OPTIMIZATION_FLAGS='$(COVERAGE_OPTIMIZATION_FLAGS)' LDFLAGS='$(LDFLAGS) --coverage'
	gcov -r -n -o test/build/coverage/src $(SRC_ROOT)/*.cpp | grep -A1 -E "^File '(src|include)/"

SANITIZERS := -fsanitize=address,undefined -fno-sanitize-recover=undefined

asan:
	+@$(VARIANT) TEST_CPP_FLAGS='$(TEST_CPP_FLAGS) $(SANITIZERS) -fno-omit-frame-pointer' TEST_OPTIMIZATION_FLAGS=-O1 LDFLAGS='$(LDFLAGS) $(SANITIZERS)'

#  The tests with RFC 7748's 1,000,000 iterations, which take about a minute.

soak:
	+@$(VARIANT) TEST_CPP_FLAGS='$(TEST_CPP_FLAGS) -DX25519_MILLION_ITERATIONS'

#  The library as built for its users: optimized, and without the limb checks, which branch on secrets.

RELEASE_FLAGS := $(CPP_FLAGS) -O2 -g

#  Random inputs, compared with OpenSSL (libssl-dev).

ROUNDS ?= 10000
SEED ?= 1

.PHONY: comparison secrets target-trace

test/build/comparison.exe: $(CPP_SRC) $(wildcard include/*.h src/*.h) test/comparison/openssl_comparison.cpp
	@mkdir -p test/build
	$(CC) $(INCLUDE_DIRS) $(RELEASE_FLAGS) $(LIMB_CHECKS) $(CPP_SRC) test/comparison/openssl_comparison.cpp -lcrypto -o $@

comparison: test/build/comparison.exe
	./$< $(ROUNDS) $(SEED)

#  Branches and indexes that depend on a secret, which Valgrind finds in the native build.  The second run has one on
#      purpose, and must fail.

test/build/secrets.exe: $(CPP_SRC) $(wildcard include/*.h src/*.h test/secrets/*)
	@mkdir -p test/build
	$(CC) $(INCLUDE_DIRS) $(RELEASE_FLAGS) -DMINIMALCRYPTO_CHECK_SECRETS $(CPP_SRC) test/secrets/valgrind_check.cpp -o $@

secrets: test/build/secrets.exe
	valgrind -q --error-exitcode=1 --track-origins=yes ./$<
	@! valgrind -q --error-exitcode=1 ./$< leak > /dev/null 2>&1 || (echo "ERROR: Valgrind missed a leak made on purpose"; exit 1)
	@echo "OK (no branch or index depends on a secret)"

#  The same in the AArch64 build, which another compiler made: published answers, then the instructions run for
#      different secrets, under qemu-aarch64 (qemu-user).

target-trace:
	@$(MAKE) -f Makefile.aarch64.mk target-programs
	qemu-aarch64 build/aarch64/known_answers.elf
	test/target/check_trace.sh build/aarch64/secret_trace.elf
	@! test/target/check_trace.sh build/aarch64/secret_leak.elf > /dev/null 2>&1 || (echo "ERROR: the trace missed a leak made on purpose"; exit 1)
