// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include <buffer>
#include <format>
#include <string.h>

#include "commands.h"
#include "inspect.h"
#include "platform/device_tree.h"

namespace
{
    using cli::CommandParser;
    using minstd::string_view;

    constexpr uint32_t MAX_CELLS_SHOWN = 16;
    constexpr uint32_t MAX_BYTES_SHOWN = 32;

    //  One or more NUL-terminated printable strings, none of them empty.

    bool IsStringList(const DeviceTreeProperty &property)
    {
        if ((property.length == 0) || (property.value[0] == 0) || (property.value[property.length - 1] != 0))
        {
            return false;
        }

        for (uint32_t i = 0; i < property.length; i++)
        {
            const uint8_t c = property.value[i];

            if ((c == 0) ? (property.value[i - 1] == 0) : ((c < 0x20) || (c > 0x7E)))
            {
                return false;
            }
        }

        return true;
    }

    void ShowProperty(const DeviceTreeProperty &property, Session &session)
    {
        line_buffer piece;

        session << minstd::format(piece, "  {}", property.name);

        if (property.length == 0)
        {
            session << "\n";
            return;
        }

        session << " = ";

        if (IsStringList(property))
        {
            const char *text = reinterpret_cast<const char *>(property.value);

            for (uint32_t i = 0; i < property.length; i += strnlen(text + i, property.length - i) + 1)
            {
                session << ((i == 0) ? string_view("\"") : string_view(", \"")) << string_view(text + i) << "\"";
            }
        }
        else if ((property.length % 4) == 0)
        {
            const uint32_t cells = property.length / 4;

            session << "<";

            for (uint32_t i = 0; (i < cells) && (i < MAX_CELLS_SHOWN); i++)
            {
                session << minstd::format(piece, (i == 0) ? "{:#010x}" : " {:#010x}", DeviceTree::BigEndian32(property.value + 4 * i));
            }

            session << ((cells > MAX_CELLS_SHOWN) ? string_view(" ...>") : string_view(">"));
        }
        else
        {
            session << "[";

            for (uint32_t i = 0; (i < property.length) && (i < MAX_BYTES_SHOWN); i++)
            {
                session << minstd::format(piece, (i == 0) ? "{:02x}" : " {:02x}", static_cast<uint32_t>(property.value[i]));
            }

            session << ((property.length > MAX_BYTES_SHOWN) ? string_view(" ...]") : string_view("]"));
        }

        session << "\n";
    }

    bool ReadDeviceTree(minstd::heap_buffer<uint8_t> &blob, size_t size)
    {
        for (size_t offset = 0; offset < size;)
        {
            const int count = sc_Inspect(INSPECT_DEVICE_TREE, offset, blob.data() + offset, size - offset);

            if (count <= 0)
            {
                return false;
            }

            offset += static_cast<size_t>(count);
        }

        return true;
    }
} // namespace

void ShowDeviceTree(CommandParser &parser, Session &session)
{
    line_buffer line;

    const auto system = InspectSystem();

    if (!system || (system->device_tree_size_ == 0))
    {
        session << minstd::format(line, "No device tree: {}\n", system ? TextOf(system->device_tree_status_) : string_view("the kernel did not say why"));
        return;
    }

    minstd::heap_buffer<uint8_t> blob(__os_dynamic_heap_resource, system->device_tree_size_);
    DeviceTree tree;

    if ((blob.buffer_size() != system->device_tree_size_) || !ReadDeviceTree(blob, blob.buffer_size()) || (tree.Open(blob.data(), blob.buffer_size()) != DeviceTree::OpenResult::SUCCESS))
    {
        session << "The device tree could not be read\n";
        return;
    }

    const char *path = parser.NextToken();

    if (path == nullptr)
    {
        path = "/";
    }

    DeviceTreeNode node;

    if (!tree.FindNode(path, node))
    {
        session << minstd::format(line, "No node {}\n", path);
        return;
    }

    session << minstd::format(line, "{} ({} bytes from {:#x})\n", path, tree.TotalSize(), system->device_tree_address_);

    DeviceTreeProperty property;

    for (bool found = tree.FirstProperty(node, property); found; found = tree.NextProperty(property))
    {
        ShowProperty(property, session);
    }

    DeviceTreeNode child;

    for (bool found = tree.FirstChild(node, child); found; found = tree.NextSibling(child, child))
    {
        session << "  " << string_view(tree.NodeName(child)) << "/\n";
    }
}
