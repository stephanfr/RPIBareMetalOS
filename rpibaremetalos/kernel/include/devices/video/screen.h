// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The kernel's side of the screen: it has the firmware allocate the framebuffer, and leaves the console's text for the EL0 driver,
//      which draws it (uapi/video.h).

#include "devices/video/video_framebuffer.h"

//  Allocates the framebuffer, and registers the CharacterIODevice "HDMI" if there is one.  Once, at boot, before stage-2 is on.
//      What is written before the channels exist is kept for the driver, up to a limit.

void RegisterScreen();

VideoFrameBuffer &GetVideoFrameBuffer();

bool ScreenPresent();

//  The framebuffer's shape, packed as uapi/video.h has it.

unsigned long VideoDriverArgument();
