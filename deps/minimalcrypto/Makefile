# Copyright 2026 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

NATIVE_TARGETS := native

ifneq (,$(filter $(NATIVE_TARGETS), $(MAKECMDGOALS)))
include Makefile.native.mk
else
include Makefile.aarch64.mk
endif

#  See Makefile.test.mk for what each one checks.

TEST_TARGETS := test coverage asan soak comparison secrets target-trace

.PHONY: $(TEST_TARGETS)
$(TEST_TARGETS):
	@$(MAKE) -f Makefile.test.mk $@
