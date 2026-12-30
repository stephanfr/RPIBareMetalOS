// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <fixed_string>

#include <minimaltcpip.h>

//  A traced frame as one line of text, for `net trace`.

using FrameText = minstd::fixed_string<320>;

FrameText DescribeFrame(const minimaltcpip::frame_trace &frame);
