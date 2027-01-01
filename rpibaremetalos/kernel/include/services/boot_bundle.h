// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <bytes>
#include <optional>
#include <string_view>

//  A loader path of "bundle:<program>" is that program's file in the boot bundle.

constexpr char BOOT_BUNDLE_PREFIX[] = "bundle:";

//  The memory the firmware loaded the boot bundle into (boot_bundle_config.h).

minstd::byte_view BootBundle();

//  The first file in 'bundle' whose record names 'program', to the end of the file's signed length.  Nothing here checks a
//      signature: OpenProgramFile() does.  Pure, so the host tests compile it.

minstd::optional<minstd::byte_view> FindInBootBundle(minstd::byte_view bundle, minstd::string_view program);
