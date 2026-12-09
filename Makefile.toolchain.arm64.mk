# Copyright 2026 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

# Use ?= so callers can override from the environment or command line.
TOOLS       ?= ${HOME}/dev_tools
THIRD_PARTY ?= ${HOME}/dev/third-party

# ── Native compiler on a Linux ARM64 host ─────────────────────────────────────

CC           := gcc
LD           := g++
AR           := ar
CPREPROCESSOR := cpp

C_CPP_SHARED_FLAGS := -Wall -nostdinc -nostdlib -fno-exceptions -fno-unwind-tables
C_FLAGS := -std=c17 $(C_CPP_SHARED_FLAGS)
CPP_FLAGS := -std=c++20 -fno-rtti $(C_CPP_SHARED_FLAGS)
OPTIMIZATION_FLAGS := -O2
LDFLAGS            :=

GCC_NATIVE_VERSION := $(shell $(CC) -dumpfullversion -dumpversion)
GCC_NATIVE_TRIPLE  := $(shell $(CC) -dumpmachine)

# ── Include paths ─────────────────────────────────────────────────────────────

INCLUDE_DIRS := \
	-I/usr/include \
	-I/usr/lib/gcc/$(GCC_NATIVE_TRIPLE)/$(GCC_NATIVE_VERSION)/include \
	-I/usr/include/$(GCC_NATIVE_TRIPLE) \
	-I/usr/include/c++/$(GCC_NATIVE_VERSION) \
	-I/usr/include/$(GCC_NATIVE_TRIPLE)/c++/$(GCC_NATIVE_VERSION)

# ── Test and coverage variables ───────────────────────────────────────────────

CPPUTEST_PATH ?= $(THIRD_PARTY)/cpputest

TEST_CFLAGS              := -g -DCPPUTEST_USE_STD_CPP_LIB=0 -DCPPUTEST_USE_STD_C_LIB=0 \
                             -DCHAR_BIT=8 -DCPPUTEST_HAVE_LONG_LONG_INT=0 \
                             -DCPPUTEST_USE_MEM_LEAK_DETECTION=0 -DINCLUDE_TEST_HELPERS
TEST_CPP_FLAGS           := $(TEST_CFLAGS)
TEST_OPTIMIZATION_FLAGS  := -O0

COVERAGE_CFLAGS              := $(TEST_CFLAGS) -fprofile-arcs -ftest-coverage
COVERAGE_CPP_FLAGS           := $(COVERAGE_CFLAGS)
COVERAGE_OPTIMIZATION_FLAGS  := -O0
