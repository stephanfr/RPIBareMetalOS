// Copyright 2023 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "os_config.h"
#include "platform/console_setting.h"

#include <array>
#include <fixed_string>

#include <minimaltcpip.h>


typedef enum class HostType : uint32_t
{
    RPI_HARDWARE = 0,
    QEMU
} HostType;

const char *ToString(HostType host);

//
//  The kernel command line will typically also include additional settings populated by the firmware
//      during the boot process.  These settings can be things like the videocore memory base, etc.
//

class KernelCommandLine
{
public:

    static constexpr const char *HOST_HARDWARE_STRING = "hardware";
    static constexpr const char *HOST_QEMU_STRING = "qemu";

    static constexpr const char *CONSOLE_SETTING = "console";
    static constexpr const char *HOST_SETTING = "host";
    static constexpr const char *VC_MEM_BASE_SETTING = "vc_mem.mem_base";
    static constexpr const char *VC_MEM_SIZE_SETTING = "vc_mem.mem_size";
    static constexpr const char *MAC_ADDRESS_SETTING = "smsc95xx.macaddr";
    static constexpr const char *DEVICE_TREE_SETTING = "devicetree";
    static constexpr const char *SD_SPEED_SETTING = "sd_speed";
    static constexpr const char *WIFI_SPEED_SETTING = "wifi_speed";

    KernelCommandLine()
    {}

    static const minstd::string &RawCommandLine()
    {
        return raw_command_line_;
    }

    static bool     FindSetting( const char* setting, minstd::string &value );

    static HostType Host();

    static ConsoleSetting Console();                                             //  The default when absent

    static bool VideocoreMemoryBase(uint32_t &value);                           //  Added by firmware
    static bool VideocoreMemorySize(uint32_t &value);                           //  Added by firmware

    static bool BoardMACAddress(minimaltcpip::mac_address &out_mac);             //  Added by firmware

    //  Where QEMU's generic loader put a device tree, since QEMU can't pass one to the supervisor (firmware_device_tree.h)

    static bool DeviceTreeAddress(uint64_t &physical_address);

    //  An SD bus's speed, sd_speed for the SD card and wifi_speed for the WiFi chip: "high" (50 MHz where the card has
    //      it) or "default" (25 MHz), for a card or board where 50 MHz proves unreliable.  High when absent; an
    //      unknown value is logged and taken as default, the safe choice.

    static bool HighSpeedBus(const char *setting);
    
private:

    static minstd::fixed_string <MAX_KERNEL_COMMAND_LINE_LENGTH>  raw_command_line_;
};

