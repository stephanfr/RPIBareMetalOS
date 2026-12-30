// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include <bytes>
#include <format>

#include "commands.h"
#include "inspect.h"
#include "management.h"

namespace
{
    using cli::CommandParser;
    using minstd::string_view;

    string_view Reason(int result)
    {
        switch (result)
        {
        case HYPERVISOR_UPDATE_BUSY:
            return "another update is running";
        case HYPERVISOR_UPDATE_NOT_SUPPORTED:
            return "the running hypervisor does not support live update";
        case HYPERVISOR_UPDATE_IMAGE_REJECTED:
            return "image rejected";
        case HYPERVISOR_UPDATE_SIGNATURE_REJECTED:
            return "not signed by a key the running hypervisor trusts";
        case HYPERVISOR_UPDATE_VERSION_TOO_OLD:
            return "older than the running hypervisor accepts";
        case HYPERVISOR_UPDATE_FORK_FAILED:
            return "could not start a joining task; update aborted";
        case HYPERVISOR_UPDATE_ABORTED:
            return "a core did not join in time; update aborted";
        case HYPERVISOR_UPDATE_INTERNAL_ERROR:
            return "internal error";
        case MANAGEMENT_NO_MEMORY:
            return "out of memory";
        default:
            return "the kernel did not take the image";
        }
    }

    void ShowVersion(Session &session, string_view before)
    {
        line_buffer line;

        if (const auto system = InspectSystem())
        {
            session << minstd::format(line, "{}v{}.{} (ABI {}.{})\n", before, system->hypervisor_major_, system->hypervisor_minor_, system->hypervisor_abi_major_, system->hypervisor_abi_minor_);
        }
    }
} // namespace

void HypervisorVersion(CommandParser &, Session &session)
{
    ShowVersion(session, "Hypervisor ");
}

//  The path is one on the boot partition, whatever the current directory is.

void UpdateHypervisor(CommandParser &parser, Session &session)
{
    line_buffer line;

    const char *name = parser.NextToken();

    if (name == nullptr)
    {
        session << "Incomplete Command\n";
        return;
    }

    //  One byte more than the kernel takes shows that a file is too long.

    using image_type = minstd::byte_buffer<HYPERVISOR_UPDATE_MAX + 1>;

    auto image = dynamic_new<image_type>();

    if (!image)
    {
        session << "Hypervisor update failed: out of memory\n";
        return;
    }

    Session::path_type path((name[0] == '/') ? "" : "/");

    path += name;

    if (const VolumeResultCode read = CardVolume(FILESYSTEM_BOOT_VOLUME).ReadFile(path, *image); read != VolumeResultCode::SUCCESS)
    {
        session << minstd::format(line, "Hypervisor update failed: file {}\n", ToString(read));
        return;
    }

    if (const int updated = sc_Manage(MANAGEMENT_UPDATE_HYPERVISOR, image->view().data(), image->view().length()); updated != MANAGEMENT_SUCCESS)
    {
        session << minstd::format(line, "Hypervisor update failed: {}\n", Reason(updated));
        return;
    }

    ShowVersion(session, "Hypervisor updated: now ");
}
