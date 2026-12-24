// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

//  Every core calls this before it leaves for the kernel.  Core 0 checks the signatures of the hypervisor and the kernel
//      where they will run, and the others wait for it.  Returns only if both are good.

void MonitorBootCheck(uint64_t core);

//  System counter ticks core 0 spent on an image (SIGNED_IMAGE_TYPE_*), or PSCI_RET_NOT_SUPPORTED for any other type.

int64_t MonitorBootCheckTicks(uint64_t image_type);
