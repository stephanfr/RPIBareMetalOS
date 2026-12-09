// Copyright 2023 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "character_io.h"

extern CharacterIODevice *stdout;
extern CharacterIODevice *stdin;

void SetStandardStreams( CharacterIODevice* new_stdout, CharacterIODevice* new_stdin );

//  To stdout as one piece (see CharacterIODevice::Write), or through EL2 where putchar_ would go there.

void WriteStdout(const char *text, size_t length);

//  From now on, output goes straight through EL2's console: for a panic, which mustn't depend on the console driver.

void UseEL2Console();
