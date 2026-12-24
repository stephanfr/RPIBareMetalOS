# Copyright 2026 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

#
#  Signature checking for the kernel, the hypervisor and the supervisor.  Each compiles the sources itself, after setting
#      CRYPTO_ROOT to this directory, with CRYPTO_C_FLAGS after its own C flags: at EL2 and EL3 this code may use no
#      FP/SIMD and call no library.
#
#  A build trusts SIGNING_KEYS, public keys as 'id:file' each, and signs its images with SIGNING_KEY under
#      SIGNING_KEY_ID.  Both default to the committed test key, for which anyone can sign: the hypervisor's banner says so.
#      A release sets all three, with absolute paths, and RELEASE=1, which refuses the test key.
#

CRYPTO_SRC := $(wildcard $(CRYPTO_ROOT)/src/*.c)
CRYPTO_HEADERS := $(wildcard $(CRYPTO_ROOT)/include/*.h)

CRYPTO_C_FLAGS := -O2 -fno-builtin -fno-tree-loop-distribute-patterns

SIGNING_TOOL := $(CRYPTO_ROOT)/tools/signing_tool.py
TEST_SIGNING_KEY := $(CRYPTO_ROOT)/keys/test_signing_key.pem

SIGNING_KEYS ?= 1:$(TEST_SIGNING_KEY)
SIGNING_KEY ?= $(TEST_SIGNING_KEY)
SIGNING_KEY_ID ?= 1

ifeq ($(RELEASE),1)
ifeq ($(abspath $(SIGNING_KEY)),$(abspath $(TEST_SIGNING_KEY)))
$(error RELEASE=1 needs SIGNING_KEY, SIGNING_KEY_ID and SIGNING_KEYS set to a release key)
endif
endif

MAKE_SIGNING_KEYS_HEADER = python3 $(SIGNING_TOOL) keys --test-key $(TEST_SIGNING_KEY) $(if $(filter 1,$(RELEASE)),--release) $(SIGNING_KEYS)
SIGN_IMAGE = python3 $(SIGNING_TOOL) sign --key $(SIGNING_KEY) --key-id $(SIGNING_KEY_ID)
