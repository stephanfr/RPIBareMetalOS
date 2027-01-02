// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  sc_ChannelClientGrant() for the tests of what servers let their clients do.  A test says what the clients have:
//
//      FakeClientGrants grants;                                //  none has anything; the kernel's id is the kernel
//      RecordBuilder record;
//      record.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_NETWORK);
//      record.Attribute(NETWORK_SCOPE_CONNECT);
//      grants.Set(7, record.Entries());                        //  copied
//
//  One at a time.

#include <stdint.h>

#include <bytes>

class FakeClientGrants
{
public:
    static constexpr uint32_t MAX_CLIENTS = 32;

    FakeClientGrants();
    ~FakeClientGrants();

    FakeClientGrants(const FakeClientGrants &) = delete;
    FakeClientGrants &operator=(const FakeClientGrants &) = delete;

    void Set(uint32_t client, minstd::byte_view entries);

    //  Of every client that has none of its own.

    void SetOthers(minstd::byte_view entries);

    //  Such a client too has nothing from then on.

    void Exit(uint32_t client);

    //  Whether a request with the kernel's id is the kernel's: if not, such a client has nothing.

    void KernelCalls(bool calls);

    //  How often the system call was made.

    uint32_t Asked() const;
};
