// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The groups of operations on the system itself (uapi/management.h), each granted by a 'system' line in a program's record.  Pure, so the
//      host tests compile it.

#include <stdint.h>

#include <optional>
#include <string_view>

#include "task/id_set.h"
#include "uapi/management.h"

typedef enum class SystemGroup : uint32_t
{
    POWER,
    PROGRAMS,
    UPDATE,
    NETWORK,
    MODULES,
    INSPECT,
    CONSOLE_INPUT,

    COUNT
} SystemGroup;

using SystemGroups = IdSet<SystemGroup>;

constexpr minstd::string_view SystemGroupName(SystemGroup group)
{
    switch (group)
    {
    case SystemGroup::POWER:
        return SYSTEM_NAME_POWER;
    case SystemGroup::PROGRAMS:
        return SYSTEM_NAME_PROGRAMS;
    case SystemGroup::UPDATE:
        return SYSTEM_NAME_UPDATE;
    case SystemGroup::NETWORK:
        return SYSTEM_NAME_NETWORK;
    case SystemGroup::MODULES:
        return SYSTEM_NAME_MODULES;
    case SystemGroup::INSPECT:
        return SYSTEM_NAME_INSPECT;
    case SystemGroup::CONSOLE_INPUT:
        return SYSTEM_NAME_CONSOLE_INPUT;
    case SystemGroup::COUNT:
        break;
    }

    return {};
}

constexpr minstd::optional<SystemGroup> FindSystemGroup(minstd::string_view name)
{
    for (uint32_t group = 0; group < static_cast<uint32_t>(SystemGroup::COUNT); group++)
    {
        if (SystemGroupName(static_cast<SystemGroup>(group)) == name)
        {
            return static_cast<SystemGroup>(group);
        }
    }

    return minstd::nullopt;
}

//  The group that one of sc_Manage()'s operations belongs to.  None for an operation that is missing here, so nobody may have it done.

constexpr minstd::optional<SystemGroup> GroupOfOperation(uint32_t operation)
{
    switch (operation)
    {
    case MANAGEMENT_HALT:
    case MANAGEMENT_REBOOT:
        return SystemGroup::POWER;

    case MANAGEMENT_LOAD_PROGRAM:
    case MANAGEMENT_SWAP_PROGRAM:
    case MANAGEMENT_PROGRAM:
        return SystemGroup::PROGRAMS;

    case MANAGEMENT_UPDATE_HYPERVISOR:
        return SystemGroup::UPDATE;

    case MANAGEMENT_CONFIGURE_NETWORK:
    case MANAGEMENT_TRACE_NETWORK:
    case MANAGEMENT_WIFI:
        return SystemGroup::NETWORK;

    case MANAGEMENT_START_COMMAND:
    case MANAGEMENT_COMMAND_RUNNING:
        return SystemGroup::MODULES;

    default:
        return minstd::nullopt;
    }
}

constexpr SystemGroups MANAGEMENT_GROUPS = {SystemGroup::POWER, SystemGroup::PROGRAMS, SystemGroup::UPDATE, SystemGroup::NETWORK, SystemGroup::MODULES};
