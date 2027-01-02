// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The filesystem service: serves the filesystem channel (filesystem.h) with FAT32 on the SD card, whose driver it calls.

#include <new>

#include "client_scopes.h"
#include "deadline.h"
#include "file_rights.h"
#include "file_service.h"
#include "start_information.h"
#include "system_calls.h"

namespace
{
    //  The kernel gives a new driver 2 s from its take-over to its first receive.

    constexpr uint32_t RESTORE_LIMIT_MS = 1500;

    constexpr uint64_t RETRY_US = 10000;

    FileService::State state;

    void TakeOpenFiles(FileService &service, const Deadline &deadline)
    {
        uint64_t length = 0;

        const int taken = sc_ProgramTakeState(&state, sizeof(state), &length);

        if ((length > 0) && ((taken != PROGRAM_SUCCESS) || !service.Restore(state, length, deadline)))
        {
            sc_Write("filesystem service: the old service's open files were not understood\n");
        }
    }

    //  Returns if the swap is called off, or its open files can't be passed on: then it serves on, and the kernel calls the swap off.

    void HandOver(const FileService &service)
    {
        service.Save(state);

        if (sc_ProgramPassState(&state, sizeof(state)) == PROGRAM_SUCCESS)
        {
            sc_ProgramHandOver();
        }
        else
        {
            sc_Sleep(RETRY_US);
        }
    }
} // namespace

extern "C" int main(const StartInformation *start)
{
    if (sc_ProgramTakeOver() != PROGRAM_SUCCESS)
    {
        sc_Write("filesystem service: it could not take over\n");
        return 1;
    }

    const Deadline restore_by(RESTORE_LIMIT_MS);

    uint64_t seed;
    uint32_t instance;

    static_assert(sizeof(seed) + sizeof(instance) <= START_RANDOM_SIZE);
    memcpy(&seed, start->random_, sizeof(seed));
    memcpy(&instance, start->random_ + sizeof(seed), sizeof(instance));

    UUID::SeedRNG(seed);

    static SdCardDevice card;

    if (!card.Connect())
    {
        sc_Write("filesystem service: the sd-card channel refused it\n");
        return 1;
    }

    uint32_t channel;
    uint64_t page;
    uint64_t data_size;

    if ((sc_ChannelOpen(CHANNEL_NAME_FILESYSTEM, &channel, &page, &data_size) != CHANNEL_SUCCESS) || (data_size < FILESYSTEM_DATA_SIZE))
    {
        sc_Write("filesystem service: the filesystem channel did not open\n");
        return 1;
    }

    static FileService service(card, instance, reinterpret_cast<uint8_t *>(page + CHANNEL_DATA_OFFSET));

    if (!service.Mount())
    {
        sc_Write("filesystem service: no volume on the SD card\n");
        return 1;
    }

    TakeOpenFiles(service, restore_by);

    static ScopesOfClients<FileRights, 16> clients;

    for (;;)
    {
        ChannelRequest from = {};

        const int length = sc_ChannelReceiveFrom(channel, CHANNEL_WAIT_FOREVER, &from);

        if (length == CHANNEL_EVENT)
        {
            continue;
        }

        if (length == CHANNEL_CLIENT_EXITED)
        {
            service.ClientExited(from.client);
            clients.Forget(from.client);
            continue;
        }

        if (length == CHANNEL_QUIESCE)
        {
            HandOver(service);
            continue;
        }

        if (length < 0)
        {
            sc_Write("filesystem service: a receive failed\n");
            return 1;
        }

        FilesystemReply reply = {.result = FILESYSTEM_BAD_REQUEST, .length = 0, .handle = 0, .size = 0};

        if (length == sizeof(FilesystemRequest))
        {
            FilesystemRequest request;

            memcpy(&request, reinterpret_cast<const void *>(page + CHANNEL_REQUEST_OFFSET), sizeof(request));
            reply = service.Serve(from.client, clients.Of(channel, from.client), request, from.data_length);
        }

        memcpy(reinterpret_cast<void *>(page + CHANNEL_REPLY_OFFSET), &reply, sizeof(reply));
        sc_ChannelReply(channel, sizeof(reply), reply.length);
    }
}
