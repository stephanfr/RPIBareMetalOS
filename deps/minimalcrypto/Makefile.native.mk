# Copyright 2026 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

include Makefile.toolchain.native.mk

MINIMALCLIB_DIR ?= ../minimalclib
MINIMALSTDLIB_DIR ?= ../minimalstdlib

CPP_SRC_DIR := src

OBJ_DIR := build/$(NATIVE_BUILD_DIR)
LIB_DIR := lib/$(NATIVE_BUILD_DIR)

LIB := $(LIB_DIR)/libminimalcrypto.a
CPP_SRC := $(wildcard $(CPP_SRC_DIR)/*.cpp)
CPP_OBJ := $(CPP_SRC:$(CPP_SRC_DIR)/%.cpp=$(OBJ_DIR)/%.o)
CPP_DEP := $(CPP_OBJ:.o=.d)
DEPFLAGS := -MMD -MP

INCLUDE_DIRS := -Iinclude -I$(MINIMALCLIB_DIR)/include -I$(MINIMALSTDLIB_DIR)/include $(INCLUDE_DIRS)

.PHONY: native lib clean

native: lib

lib: $(LIB)

$(LIB): $(CPP_OBJ)
	@/bin/mkdir -p $(LIB_DIR)
	/bin/rm -f $(LIB)
	$(AR) rcs $(LIB) $(CPP_OBJ)

$(OBJ_DIR)/%.o: $(CPP_SRC_DIR)/%.cpp
	@/bin/mkdir -p $(OBJ_DIR)
	$(CC) $(INCLUDE_DIRS) $(CPP_FLAGS) $(OPTIMIZATION_FLAGS) $(DEPFLAGS) -c $< -o $@

-include $(CPP_DEP)

clean:
	/bin/rm -rf $(LIB_DIR) $(OBJ_DIR)
