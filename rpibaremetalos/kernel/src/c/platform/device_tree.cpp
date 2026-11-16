// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "platform/device_tree.h"

#include <string.h>

namespace
{
    constexpr uint32_t FDT_BEGIN_NODE = 1;
    constexpr uint32_t FDT_END_NODE = 2;
    constexpr uint32_t FDT_PROP = 3;
    constexpr uint32_t FDT_NOP = 4;
    constexpr uint32_t FDT_END = 9;

    constexpr uint32_t VERSION = 17;

    constexpr uint32_t HEADER_TOTAL_SIZE = 4;
    constexpr uint32_t HEADER_STRUCT_OFFSET = 8;
    constexpr uint32_t HEADER_STRINGS_OFFSET = 12;
    constexpr uint32_t HEADER_VERSION = 20;
    constexpr uint32_t HEADER_LAST_COMPATIBLE_VERSION = 24;
    constexpr uint32_t HEADER_STRINGS_SIZE = 32;
    constexpr uint32_t HEADER_STRUCT_SIZE = 36;

    constexpr uint32_t TOKEN_SIZE = 4;
    constexpr uint32_t PROPERTY_HEADER_SIZE = 12; //  token, length, name offset

    uint64_t Align4(uint64_t value)
    {
        return (value + 3) & ~static_cast<uint64_t>(3);
    }

    //  Whether a node name matches one path component: exactly, or up to its unit address when the component has
    //      none.

    bool NameMatches(const char *node_name, const char *component, size_t length)
    {
        if (strncmp(node_name, component, length) != 0)
        {
            return false;
        }

        if (node_name[length] == '\0')
        {
            return true;
        }

        return (node_name[length] == '@') && (memchr(component, '@', length) == nullptr);
    }
} // namespace

DeviceTree::OpenResult DeviceTree::Open(const void *blob, size_t size)
{
    blob_ = nullptr;
    total_size_ = 0;

    if ((blob == nullptr) || (size < HEADER_SIZE))
    {
        return OpenResult::TOO_SMALL;
    }

    const uint8_t *bytes = static_cast<const uint8_t *>(blob);

    if (BigEndian32(bytes) != MAGIC)
    {
        return OpenResult::BAD_MAGIC;
    }

    if ((BigEndian32(bytes + HEADER_VERSION) < VERSION) || (BigEndian32(bytes + HEADER_LAST_COMPATIBLE_VERSION) > VERSION))
    {
        return OpenResult::BAD_VERSION;
    }

    const uint32_t total_size = BigEndian32(bytes + HEADER_TOTAL_SIZE);

    if ((total_size < HEADER_SIZE) || (total_size > size))
    {
        return OpenResult::BAD_TOTAL_SIZE;
    }

    const uint32_t struct_offset = BigEndian32(bytes + HEADER_STRUCT_OFFSET);
    const uint32_t struct_size = BigEndian32(bytes + HEADER_STRUCT_SIZE);
    const uint32_t strings_offset = BigEndian32(bytes + HEADER_STRINGS_OFFSET);
    const uint32_t strings_size = BigEndian32(bytes + HEADER_STRINGS_SIZE);

    if ((struct_offset < HEADER_SIZE) || ((struct_offset % TOKEN_SIZE) != 0) || ((struct_size % TOKEN_SIZE) != 0) ||
        (static_cast<uint64_t>(struct_offset) + struct_size > total_size) || (strings_offset < HEADER_SIZE) ||
        (static_cast<uint64_t>(strings_offset) + strings_size > total_size))
    {
        return OpenResult::BAD_BLOCKS;
    }

    blob_ = bytes;
    total_size_ = total_size;
    struct_offset_ = struct_offset;
    struct_size_ = struct_size;
    strings_offset_ = strings_offset;
    strings_size_ = strings_size;

    const OpenResult result = CheckStructure();

    if (result != OpenResult::SUCCESS)
    {
        blob_ = nullptr;
        total_size_ = 0;
    }

    return result;
}

bool DeviceTree::Token(uint32_t offset, uint32_t &token) const
{
    if (((offset % TOKEN_SIZE) != 0) || (static_cast<uint64_t>(offset) + TOKEN_SIZE > struct_size_))
    {
        return false;
    }

    token = BigEndian32(blob_ + struct_offset_ + offset);

    return true;
}

bool DeviceTree::SkipNops(uint32_t &offset) const
{
    uint32_t token;

    while (Token(offset, token))
    {
        if (token != FDT_NOP)
        {
            return true;
        }

        offset += TOKEN_SIZE;
    }

    return false;
}

bool DeviceTree::AfterNodeName(uint32_t node_offset, uint32_t &offset) const
{
    const uint64_t name_offset = static_cast<uint64_t>(node_offset) + TOKEN_SIZE;

    if (name_offset >= struct_size_)
    {
        return false;
    }

    const char *name = reinterpret_cast<const char *>(blob_ + struct_offset_ + name_offset);
    const size_t room = struct_size_ - name_offset;
    const size_t length = strnlen(name, room);

    if (length == room)
    {
        return false;
    }

    const uint64_t after = Align4(name_offset + length + 1);

    if (after > struct_size_)
    {
        return false;
    }

    offset = static_cast<uint32_t>(after);

    return true;
}

bool DeviceTree::ReadPropertyAt(uint32_t offset, DeviceTreeProperty &property) const
{
    uint32_t token;

    if (!Token(offset, token) || (token != FDT_PROP) || (static_cast<uint64_t>(offset) + PROPERTY_HEADER_SIZE > struct_size_))
    {
        return false;
    }

    const uint8_t *header = blob_ + struct_offset_ + offset;
    const uint32_t length = BigEndian32(header + 4);
    const uint32_t name_offset = BigEndian32(header + 8);

    if ((static_cast<uint64_t>(offset) + PROPERTY_HEADER_SIZE + length > struct_size_) || (name_offset >= strings_size_))
    {
        return false;
    }

    const char *name = reinterpret_cast<const char *>(blob_ + strings_offset_ + name_offset);

    if (strnlen(name, strings_size_ - name_offset) == strings_size_ - name_offset)
    {
        return false;
    }

    property.offset = offset;
    property.name = name;
    property.value = header + PROPERTY_HEADER_SIZE;
    property.length = length;

    return true;
}

bool DeviceTree::AfterProperty(uint32_t property_offset, uint32_t &offset) const
{
    DeviceTreeProperty property;

    if (!ReadPropertyAt(property_offset, property))
    {
        return false;
    }

    const uint64_t after = Align4(static_cast<uint64_t>(property_offset) + PROPERTY_HEADER_SIZE + property.length);

    if (after > struct_size_)
    {
        return false;
    }

    offset = static_cast<uint32_t>(after);

    return true;
}

bool DeviceTree::AfterNode(uint32_t node_offset, uint32_t &offset) const
{
    if (!AfterNodeName(node_offset, offset))
    {
        return false;
    }

    uint32_t depth = 1;
    uint32_t token;

    while (Token(offset, token))
    {
        switch (token)
        {
        case FDT_BEGIN_NODE:
            if (!AfterNodeName(offset, offset))
            {
                return false;
            }

            depth++;
            break;

        case FDT_END_NODE:
            offset += TOKEN_SIZE;

            if (--depth == 0)
            {
                return true;
            }

            break;

        case FDT_PROP:
            if (!AfterProperty(offset, offset))
            {
                return false;
            }

            break;

        case FDT_NOP:
            offset += TOKEN_SIZE;
            break;

        default:
            return false;
        }
    }

    return false;
}

DeviceTree::OpenResult DeviceTree::CheckStructure() const
{
    uint32_t offset = 0;
    uint32_t depth = 0;
    bool seen_root = false;
    uint32_t token;

    while (Token(offset, token))
    {
        switch (token)
        {
        case FDT_BEGIN_NODE:
            if (((depth == 0) && seen_root) || (depth >= MAX_DEPTH) || !AfterNodeName(offset, offset))
            {
                return OpenResult::BAD_STRUCTURE;
            }

            depth++;
            seen_root = true;
            break;

        case FDT_END_NODE:
            if (depth == 0)
            {
                return OpenResult::BAD_STRUCTURE;
            }

            depth--;
            offset += TOKEN_SIZE;
            break;

        case FDT_PROP:
            if ((depth == 0) || !AfterProperty(offset, offset))
            {
                return OpenResult::BAD_STRUCTURE;
            }

            break;

        case FDT_NOP:
            offset += TOKEN_SIZE;
            break;

        case FDT_END:
            return ((depth == 0) && seen_root) ? OpenResult::SUCCESS : OpenResult::BAD_STRUCTURE;

        default:
            return OpenResult::BAD_STRUCTURE;
        }
    }

    return OpenResult::BAD_STRUCTURE;
}

bool DeviceTree::Root(DeviceTreeNode &node) const
{
    if (!IsValid())
    {
        return false;
    }

    uint32_t offset = 0;
    uint32_t token;

    if (!SkipNops(offset) || !Token(offset, token) || (token != FDT_BEGIN_NODE))
    {
        return false;
    }

    node.offset = offset;

    return true;
}

const char *DeviceTree::NodeName(const DeviceTreeNode &node) const
{
    uint32_t after;

    if (!IsValid() || !AfterNodeName(node.offset, after))
    {
        return "";
    }

    return reinterpret_cast<const char *>(blob_ + struct_offset_ + node.offset + TOKEN_SIZE);
}

bool DeviceTree::FirstChild(const DeviceTreeNode &node, DeviceTreeNode &child) const
{
    uint32_t offset;
    uint32_t token;

    if (!IsValid() || !AfterNodeName(node.offset, offset))
    {
        return false;
    }

    while (SkipNops(offset) && Token(offset, token))
    {
        if (token == FDT_BEGIN_NODE)
        {
            child.offset = offset;
            return true;
        }

        if ((token != FDT_PROP) || !AfterProperty(offset, offset))
        {
            return false;
        }
    }

    return false;
}

bool DeviceTree::NextSibling(const DeviceTreeNode &node, DeviceTreeNode &sibling) const
{
    uint32_t offset;
    uint32_t token;

    if (!IsValid() || !AfterNode(node.offset, offset) || !SkipNops(offset) || !Token(offset, token) ||
        (token != FDT_BEGIN_NODE))
    {
        return false;
    }

    sibling.offset = offset;

    return true;
}

bool DeviceTree::FirstProperty(const DeviceTreeNode &node, DeviceTreeProperty &property) const
{
    uint32_t offset;

    return IsValid() && AfterNodeName(node.offset, offset) && SkipNops(offset) && ReadPropertyAt(offset, property);
}

bool DeviceTree::NextProperty(DeviceTreeProperty &property) const
{
    uint32_t offset;

    return IsValid() && AfterProperty(property.offset, offset) && SkipNops(offset) && ReadPropertyAt(offset, property);
}

bool DeviceTree::FindProperty(const DeviceTreeNode &node, const char *name, DeviceTreeProperty &property) const
{
    if (name == nullptr)
    {
        return false;
    }

    for (bool found = FirstProperty(node, property); found; found = NextProperty(property))
    {
        if (strncmp(property.name, name, MAX_PATH_LENGTH) == 0)
        {
            return true;
        }
    }

    return false;
}

bool DeviceTree::FindChild(const DeviceTreeNode &parent, const char *name, size_t name_length, DeviceTreeNode &child) const
{
    for (bool found = FirstChild(parent, child); found; found = NextSibling(child, child))
    {
        if (NameMatches(NodeName(child), name, name_length))
        {
            return true;
        }
    }

    return false;
}

bool DeviceTree::Walk(const char *path, DeviceTreeNode start, DeviceTreeNode &node) const
{
    DeviceTreeNode current = start;
    size_t position = 0;

    while (path[position] != '\0')
    {
        while (path[position] == '/')
        {
            position++;
        }

        size_t length = 0;

        while ((path[position + length] != '\0') && (path[position + length] != '/'))
        {
            length++;
        }

        if (length == 0)
        {
            break;
        }

        if (!FindChild(current, path + position, length, current))
        {
            return false;
        }

        position += length;
    }

    node = current;

    return true;
}

bool DeviceTree::FindNode(const char *path, DeviceTreeNode &node) const
{
    DeviceTreeNode root;

    if ((path == nullptr) || (path[0] == '\0') || (strnlen(path, MAX_PATH_LENGTH) == MAX_PATH_LENGTH) || !Root(root))
    {
        return false;
    }

    if (path[0] == '/')
    {
        return Walk(path, root, node);
    }

    //  An alias: its value is a full path, and the rest of 'path' continues from that node.

    size_t alias_length = 0;

    while ((path[alias_length] != '\0') && (path[alias_length] != '/'))
    {
        alias_length++;
    }

    DeviceTreeNode aliases;
    DeviceTreeProperty alias;

    if (!FindChild(root, "aliases", 7, aliases))
    {
        return false;
    }

    for (bool found = FirstProperty(aliases, alias); found; found = NextProperty(alias))
    {
        if ((strncmp(alias.name, path, alias_length) == 0) && (alias.name[alias_length] == '\0'))
        {
            const char *target = reinterpret_cast<const char *>(alias.value);

            if ((alias.length < 2) || (target[0] != '/') || (target[alias.length - 1] != '\0'))
            {
                return false;
            }

            DeviceTreeNode aliased;

            return Walk(target, root, aliased) && Walk(path + alias_length, aliased, node);
        }
    }

    return false;
}

bool DeviceTree::FindNodeByPhandle(uint32_t phandle, DeviceTreeNode &node) const
{
    //  Depth first, without recursion: 'path' holds the node being visited and its ancestors.

    DeviceTreeNode path[MAX_DEPTH];
    uint32_t depth = 1;

    if ((phandle == 0) || (phandle == 0xFFFFFFFF) || !Root(path[0]))
    {
        return false;
    }

    while (depth > 0)
    {
        const DeviceTreeNode &current = path[depth - 1];
        uint32_t value;

        if (ReadU32(current, "phandle", value) && (value == phandle))
        {
            node = current;
            return true;
        }

        if ((depth < MAX_DEPTH) && FirstChild(current, path[depth]))
        {
            depth++;
            continue;
        }

        while ((depth > 0) && !NextSibling(path[depth - 1], path[depth - 1]))
        {
            depth--;
        }
    }

    return false;
}

bool DeviceTree::ReadU32(const DeviceTreeNode &node, const char *name, uint32_t &value) const
{
    DeviceTreeProperty property;

    if (!FindProperty(node, name, property) || (property.length != sizeof(uint32_t)))
    {
        return false;
    }

    value = BigEndian32(property.value);

    return true;
}

bool DeviceTree::ReadString(const DeviceTreeNode &node, const char *name, const char *&value) const
{
    DeviceTreeProperty property;

    if (!FindProperty(node, name, property) || (property.length == 0) ||
        (memchr(property.value, '\0', property.length) == nullptr))
    {
        return false;
    }

    value = reinterpret_cast<const char *>(property.value);

    return true;
}
