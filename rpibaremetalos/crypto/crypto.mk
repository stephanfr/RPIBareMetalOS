# Copyright 2026 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

#
#  Signature checking for the kernel, the hypervisor and the supervisor.  Each compiles the sources itself, after setting
#      CRYPTO_ROOT to this directory, with CRYPTO_C_FLAGS after its own C flags: at EL2 and EL3 this code may use no
#      FP/SIMD and call no library.
#
#  A release sets SIGNING_KEYS to its own public keys, 'id:file' each.  The default is the committed test key, for which
#      anyone can sign; signing_keys.h says so in SIGNING_KEYS_INCLUDE_TEST_KEY.
#

CRYPTO_SRC := $(wildcard $(CRYPTO_ROOT)/src/*.c)
CRYPTO_HEADERS := $(wildcard $(CRYPTO_ROOT)/include/*.h)

CRYPTO_C_FLAGS := -O2 -fno-builtin -fno-tree-loop-distribute-patterns

SIGNING_TOOL := $(CRYPTO_ROOT)/tools/signing_tool.py
TEST_SIGNING_KEY := $(CRYPTO_ROOT)/keys/test_signing_key.pem

SIGNING_KEYS ?= 1:$(TEST_SIGNING_KEY)
