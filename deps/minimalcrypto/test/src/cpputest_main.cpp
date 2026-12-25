// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include <CppUTest/CommandLineTestRunner.h>

#undef EOF
#include <stdio.h>

//  minimalstdio's printf family writes through putchar_.

extern "C" void putchar_(char c)
{
    putchar(c);
}

int main(int argc, char **argv)
{
    return CommandLineTestRunner::RunAllTests(argc, argv);
}
