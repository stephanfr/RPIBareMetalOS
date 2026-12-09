// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  What a driver needs of libc's string.h, which EL0 doesn't have.  The compiler also calls these for struct copies
//      and initialisers.  Byte loops: drivers copy little, and device registers never go through these.

#include "user_string.h"

void *memcpy(void *destination, const void *source, size_t length)
{
    uint8_t *to = (uint8_t *)destination;
    const uint8_t *from = (const uint8_t *)source;

    for (size_t i = 0; i < length; i++)
    {
        to[i] = from[i];
    }

    return destination;
}

void *memmove(void *destination, const void *source, size_t length)
{
    uint8_t *to = (uint8_t *)destination;
    const uint8_t *from = (const uint8_t *)source;

    if ((to < from) || (to >= from + length))
    {
        return memcpy(destination, source, length);
    }

    for (size_t i = length; i > 0; i--)
    {
        to[i - 1] = from[i - 1];
    }

    return destination;
}

void *memset(void *destination, int value, size_t length)
{
    uint8_t *to = (uint8_t *)destination;

    for (size_t i = 0; i < length; i++)
    {
        to[i] = (uint8_t)value;
    }

    return destination;
}

int memcmp(const void *left, const void *right, size_t length)
{
    const uint8_t *a = (const uint8_t *)left;
    const uint8_t *b = (const uint8_t *)right;

    for (size_t i = 0; i < length; i++)
    {
        if (a[i] != b[i])
        {
            return (a[i] < b[i]) ? -1 : 1;
        }
    }

    return 0;
}

size_t strnlen(const char *text, size_t maximum)
{
    size_t length = 0;

    while ((length < maximum) && (text[length] != '\0'))
    {
        length++;
    }

    return length;
}
