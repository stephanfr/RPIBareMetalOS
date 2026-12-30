// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "services/boot_bundle.h"

#include <stddef.h>
#include <stdint.h>

#include "boot_bundle_config.h"
#include "hypervisor_config.h"
#include "platform/address_space_layout.h"
#include "signed_image.h"
#include "uapi/program_record.h"

namespace
{
    using minstd::byte_view;
    using minstd::string_view;

    static_assert((BOOT_BUNDLE_ADDRESS % BOOT_BUNDLE_SIZE) == 0, "the bundle is mapped as one block");

    //  The image at the start of 'bytes', or an empty view if there is none of that type.

    byte_view LeadingImage(byte_view bytes, uint8_t type, size_t header_offset)
    {
        const byte_view header = bytes.subview(header_offset, SIGNED_IMAGE_HEADER_SIZE);
        const uint64_t length = header.le64(SIGNED_IMAGE_HDR_LENGTH);

        if ((header.le32(SIGNED_IMAGE_HDR_MAGIC) != SIGNED_IMAGE_MAGIC) || (header[SIGNED_IMAGE_HDR_TYPE] != type) ||
            (length < header_offset + SIGNED_IMAGE_HEADER_SIZE) || (length > bytes.length()))
        {
            return byte_view();
        }

        return bytes.first(length);
    }

    byte_view After(byte_view bytes, byte_view image)
    {
        return bytes.subview((image.length() + BOOT_BUNDLE_ALIGNMENT - 1) & ~static_cast<size_t>(BOOT_BUNDLE_ALIGNMENT - 1));
    }

    bool Names(byte_view file, string_view program)
    {
        const byte_view name = file.subview(PROGRAM_FILE_RECORD_OFFSET + offsetof(ProgramRecord, name_), PROGRAM_NAME_LENGTH);

        if ((program.length() >= name.length()) || (name[program.length()] != 0))
        {
            return false;
        }

        return string_view(reinterpret_cast<const char *>(name.data()), program.length()) == program;
    }
} // namespace

byte_view BootBundle()
{
    return byte_view(reinterpret_cast<const uint8_t *>(PhysicalToKernelVirtualAddress(BOOT_BUNDLE_ADDRESS)), BOOT_BUNDLE_SIZE);
}

minstd::optional<byte_view> FindInBootBundle(byte_view bundle, string_view program)
{
    const byte_view hypervisor = LeadingImage(bundle, SIGNED_IMAGE_TYPE_HYPERVISOR, HYPERVISOR_HDR_SIGNED);

    if (hypervisor.empty())
    {
        return minstd::nullopt;
    }

    byte_view rest = After(bundle, hypervisor);

    for (byte_view file = LeadingImage(rest, SIGNED_IMAGE_TYPE_PROGRAM, 0); !file.empty(); file = LeadingImage(rest, SIGNED_IMAGE_TYPE_PROGRAM, 0))
    {
        if (Names(file, program))
        {
            return file;
        }

        rest = After(rest, file);
    }

    return minstd::nullopt;
}
