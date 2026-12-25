// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <bytes>
#include <random>

//  Random numbers fit for keys, as long as 'source' was a hardware RNG.  GetGeneralRNG()'s are not.

//  Once, at boot, before anything else here is called.

void SeedSecureRandom(minstd::random_device &source);

//  Fills 'bytes'.  From any core, interrupt handlers included.

void SecureRandom(minstd::byte_region bytes);
