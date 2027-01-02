// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  What a client of the USB driver may ask for, by the attributes of usb.h.

#include "client_scopes.h"
#include "usb.h"

struct UsbRights
{
    static bool Understands(const ScopeAttribute &attribute)
    {
        return attribute.Is(USB_SCOPE_LIST, PROGRAM_VALUE_NONE) || attribute.Is(USB_SCOPE_READ_BLOCKS, PROGRAM_VALUE_NONE) ||
               attribute.Is(USB_SCOPE_WRITE_BLOCKS, PROGRAM_VALUE_NONE);
    }
};

inline bool MayAskUsbFor(const ClientScopes &client, uint32_t operation)
{
    return client.AnyLine([operation](const ScopeLine &line)
                          {
                              bool allowed = false;

                              line.ForEach([&](const ScopeAttribute &attribute)
                                           {
                                               const bool blocks = attribute.Is(USB_SCOPE_READ_BLOCKS) || attribute.Is(USB_SCOPE_WRITE_BLOCKS);

                                               switch (operation)
                                               {
                                               case USB_OP_LIST:
                                                   allowed = allowed || attribute.Is(USB_SCOPE_LIST);
                                                   break;
                                               case USB_OP_CAPACITY:
                                               case USB_OP_SENSE:
                                                   allowed = allowed || blocks;
                                                   break;
                                               case USB_OP_READ_BLOCKS:
                                                   allowed = allowed || attribute.Is(USB_SCOPE_READ_BLOCKS);
                                                   break;
                                               case USB_OP_WRITE_BLOCKS:
                                                   allowed = allowed || attribute.Is(USB_SCOPE_WRITE_BLOCKS);
                                                   break;
                                               default:
                                                   break;
                                               }
                                           });

                              return allowed;
                          });
}
