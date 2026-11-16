// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stddef.h>
#include <stdint.h>

//  A read-only view of a flattened device tree (the Devicetree Specification's FDT, version 17): the blob the
//      firmware passes at boot.  Open() checks the whole structure once, so a truncated or corrupt blob is refused
//      there; every accessor still checks its offsets, so no call reads outside the blob.  The blob must outlive the
//      view and never change.
//
//  A path component without a unit address matches a node whose name has one ("/cpus/cpu" finds "cpu@0"), and a
//      path that doesn't start with '/' starts with an alias from /aliases.
//
//      DeviceTreeNode wifi;
//      DeviceTreeProperty mac;
//      if (tree.FindNode("/axi/mmc@1100000/wifi@1", wifi) && tree.FindProperty(wifi, "local-mac-address", mac)) ...

struct DeviceTreeNode
{
    uint32_t offset; //  of its BEGIN_NODE token, in the structure block
};

struct DeviceTreeProperty
{
    uint32_t offset; //  of its PROP token, in the structure block
    const char *name;
    const uint8_t *value;
    uint32_t length;
};

class DeviceTree
{
public:
    static constexpr uint32_t MAGIC = 0xD00DFEED;
    static constexpr uint32_t HEADER_SIZE = 40;
    static constexpr uint32_t MAX_DEPTH = 32;
    static constexpr size_t MAX_PATH_LENGTH = 256;

    typedef enum class OpenResult : uint32_t
    {
        SUCCESS = 0,
        TOO_SMALL,
        BAD_MAGIC,
        BAD_VERSION,
        BAD_TOTAL_SIZE, //  larger than the bytes given
        BAD_BLOCKS,     //  the structure or strings block lies outside the blob, or is misaligned
        BAD_STRUCTURE,  //  a token, name or property that doesn't parse, unbalanced nodes, or nesting past MAX_DEPTH
    } OpenResult;

    DeviceTree() = default;

    OpenResult Open(const void *blob, size_t size);

    bool IsValid() const
    {
        return blob_ != nullptr;
    }

    const uint8_t *Blob() const
    {
        return blob_;
    }

    uint32_t TotalSize() const
    {
        return total_size_;
    }

    bool Root(DeviceTreeNode &node) const;
    bool FindNode(const char *path, DeviceTreeNode &node) const;

    //  The node whose "phandle" property is 'phandle', as another node's reference to it ("clocks = <8>") names it.

    bool FindNodeByPhandle(uint32_t phandle, DeviceTreeNode &node) const;

    const char *NodeName(const DeviceTreeNode &node) const; //  "" for the root

    bool FirstChild(const DeviceTreeNode &node, DeviceTreeNode &child) const;
    bool NextSibling(const DeviceTreeNode &node, DeviceTreeNode &sibling) const;

    bool FirstProperty(const DeviceTreeNode &node, DeviceTreeProperty &property) const;
    bool NextProperty(DeviceTreeProperty &property) const;
    bool FindProperty(const DeviceTreeNode &node, const char *name, DeviceTreeProperty &property) const;

    //  A 32-bit cell property, or a NUL-terminated string property (the first string of a list).

    bool ReadU32(const DeviceTreeNode &node, const char *name, uint32_t &value) const;
    bool ReadString(const DeviceTreeNode &node, const char *name, const char *&value) const;

    static uint32_t BigEndian32(const uint8_t *bytes)
    {
        return (static_cast<uint32_t>(bytes[0]) << 24) | (static_cast<uint32_t>(bytes[1]) << 16) |
               (static_cast<uint32_t>(bytes[2]) << 8) | static_cast<uint32_t>(bytes[3]);
    }

private:
    const uint8_t *blob_ = nullptr;
    uint32_t total_size_ = 0;
    uint32_t struct_offset_ = 0;
    uint32_t struct_size_ = 0;
    uint32_t strings_offset_ = 0;
    uint32_t strings_size_ = 0;

    bool Token(uint32_t offset, uint32_t &token) const;
    bool SkipNops(uint32_t &offset) const;
    bool AfterNodeName(uint32_t node_offset, uint32_t &offset) const;
    bool AfterProperty(uint32_t property_offset, uint32_t &offset) const;
    bool AfterNode(uint32_t node_offset, uint32_t &offset) const;
    bool ReadPropertyAt(uint32_t offset, DeviceTreeProperty &property) const;
    bool FindChild(const DeviceTreeNode &parent, const char *name, size_t name_length, DeviceTreeNode &child) const;
    bool Walk(const char *path, DeviceTreeNode start, DeviceTreeNode &node) const;
    OpenResult CheckStructure() const;
};
