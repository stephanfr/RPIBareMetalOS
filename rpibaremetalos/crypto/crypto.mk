# Copyright 2026 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

#
#  Signature checking for the kernel, the hypervisor and the supervisor.  Each compiles the sources itself, after setting
#      CRYPTO_ROOT to this directory, with CRYPTO_INCLUDES first and CRYPTO_FLAGS after its own C++ flags, and links
#      MINIMALCRYPTO_LIB: at EL2 and EL3 this code may use no FP/SIMD and call no other library.
#
#  A build trusts SIGNING_KEYS, public keys as 'id:file' each, and signs its images with SIGNING_KEY under
#      SIGNING_KEY_ID.  Both default to the committed test key, for which anyone can sign: the hypervisor's banner says so.
#      A release sets all three, with absolute paths, and RELEASE=1, which refuses the test key and leaves out the tests.  Only
#      a release signs with another key, or the boards that trust it would run a build with the tests.
#

CRYPTO_SRC := $(wildcard $(CRYPTO_ROOT)/src/*.cpp)
CRYPTO_HEADERS := $(wildcard $(CRYPTO_ROOT)/include/*.h)

CRYPTO_FLAGS := -O2 -fno-builtin -fno-tree-loop-distribute-patterns

CRYPTO_DEPS_ROOT := $(CRYPTO_ROOT)/../../deps
MINIMALCRYPTO_DIR := $(CRYPTO_DEPS_ROOT)/minimalcrypto
MINIMALCRYPTO_LIB := $(MINIMALCRYPTO_DIR)/lib/aarch64/libminimalcrypto.a

CRYPTO_INCLUDES := -I$(CRYPTO_ROOT)/include $(foreach lib,minimalcrypto minimalstdlib minimalclib,-I$(CRYPTO_DEPS_ROOT)/$(lib)/include)

#  For the builds that can run on their own.  Only the archive: the library's checks, which the kernel's build runs, write
#      files that two builds at once would share.

BUILD_MINIMALCRYPTO = $(MAKE) -C $(MINIMALCRYPTO_DIR) lib/aarch64/libminimalcrypto.a

SIGNING_TOOL := $(CRYPTO_ROOT)/tools/signing_tool.py
TEST_SIGNING_KEY := $(CRYPTO_ROOT)/keys/test_signing_key.pem

SIGNING_KEYS ?= 1:$(TEST_SIGNING_KEY)
SIGNING_KEY ?= $(TEST_SIGNING_KEY)
SIGNING_KEY_ID ?= 1

#  Cleaning signs nothing.

ifneq ($(MAKECMDGOALS),clean)
ifeq ($(abspath $(SIGNING_KEY)),$(abspath $(TEST_SIGNING_KEY)))
ifeq ($(RELEASE),1)
$(error RELEASE=1 needs SIGNING_KEY, SIGNING_KEY_ID and SIGNING_KEYS set to a release key)
endif
else ifneq ($(RELEASE),1)
$(error only a build with RELEASE=1 may be signed with a key other than the test key)
endif
endif

MAKE_SIGNING_KEYS_HEADER = python3 $(SIGNING_TOOL) keys --test-key $(TEST_SIGNING_KEY) $(if $(filter 1,$(RELEASE)),--release) $(SIGNING_KEYS)
SIGN_IMAGE = python3 $(SIGNING_TOOL) sign --key $(SIGNING_KEY) --key-id $(SIGNING_KEY_ID)
