// Copyright 2023 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include <stddef.h>
#include <string.h>

#include <fixed_string>
#include <minimalstdio.h>

#include "platform/platform_info.h"
#include "platform/exception_manager.h"
#include "platform/firmware_device_tree.h"
#include "devices/wifi_chip.h"
#include "platform/memory_manager.h"
#include "platform/platform_sw_rngs.h"
#include "platform/kernel_command_line.h"

#include "platform/rpi3/rpi3_exception_manager.h"
#include "platform/rpi4/rpi4_exception_manager.h"
#include "platform/rpi5/rpi5_exception_manager.h"

#include "platform/rpi3/rpi3_platform_info.h"
#include "platform/rpi4/rpi4_platform_info.h"
#include "platform/rpi5/rpi5_platform_info.h"

#include "devices/rpi3/rpi3_device_registrar.h"
#include "devices/rpi4/rpi4_device_registrar.h"
#include "devices/rpi5/rpi5_device_registrar.h"

#include "devices/console_proxy.h"
#include "devices/rng_proxy.h"
#include "devices/sd_card_setup.h"
#include "devices/std_streams.h"

#include "devices/video/screen.h"

#include "platform/mmu_manager.h"

#include "services/secure_random.h"
#include "services/uuid.h"
#include "services/stats_db/stats_db.h"

#include "devices/physical_timer.h"
#include "devices/log.h"

//  Global flag to indicate if the platform has been initialized

bool __platform_initialized = false;

//  Globals for platform info, exception manager and memory manager

static const PlatformInfo *__platform_info = nullptr;
static ExceptionManager *__exception_manager = nullptr;
static MemoryManager *__memory_manager = nullptr;

//  SW RNG fallback for when no hardware RNG is available (e.g. under QEMU).
//  Wraps minstd::xoroshiro128_plus_plus to satisfy the minstd::random_device interface.

namespace
{
    class xoroshiro_random_device : public minstd::random_device
    {
    public:
        explicit xoroshiro_random_device(const minstd::xoroshiro128_plus_plus::seed_type &seed) noexcept
            : rng_(seed)
        {
        }

        result_type operator()() override
        {
            return static_cast<result_type>(rng_());
        }

    private:
        minstd::xoroshiro128_plus_plus rng_;
    };
}

//  To initialize SW RNG - implementation in 'platform_sw_rngs.cpp' but I do not want to expose in header.

extern void InitializeSWRandomNumberGenerators(MurmurHash64ASeed os_entity_hash_seed,
                                               minstd::xoroshiro128_plus_plus::seed_type xoroshiro_seed);

//  Function to setup serial console

bool SetupSerialConsole()
{
    //  Set stdout

    auto console = GetOSEntityRegistry().GetEntityByAlias<CharacterIODevice>("CONSOLE");

    if (console.Failed())
    {
        return false;
    }

    CharacterIODevice &char_io_device = *console;

    SetStandardOutput(&char_io_device);

    //  Finished with success

    return true;
}

//  Once the console exists, as nothing could be printed when the setting was read.

static void ReportConsoleSetting(const ConsoleSetting &setting, uint32_t line_speed)
{
    if (setting.port_ != ConsolePort::UART0)
    {
        printf("WARNING: the command line's console port %s: using UART0 (ttys0)\n",
               (setting.port_ == ConsolePort::UART1) ? "is UART1, which no board here sets up" : "is unknown");
    }

    if (setting.speed_refused_)
    {
        printf("WARNING: the command line's console speed isn't one from 9600 to 115200: using the default\n");
    }

    printf("Console speed: %u baud (%u requested)\n", line_speed, static_cast<uint32_t>(setting.baud_rate_));
}

static void ReportScreen()
{
    if (!ScreenPresent())
    {
        printf("Screen: none, the firmware gave no framebuffer\n");
        return;
    }

    const VideoFrameBuffer &screen = GetVideoFrameBuffer();

    printf("Screen: %ux%u, %u bits per pixel\n", screen.Width(), screen.Height(), screen.BytesPerPixel() * 8);
}

//  Function to setup platform specific code
//      Declare it as 'extern "C"' so that it is not mangled and we can call it from the startup assembly code.

extern "C" void InitializePlatform() __attribute__((used));

extern "C" void initialize_dynamic_heap();

void InitializePlatform()
{
    //  TODO - figure out how to signal error messages

    if (__platform_initialized)
    {
        return;
    }

    //  The dynamic heap has to exist before the first dynamic_new.
    //      Safe here: start.S runs the .init_array static constructors before calling
    //      InitializePlatform(), which is the ordering this call actually depends on.

    initialize_dynamic_heap();

    //  First thing, initialize the MMU manager
    //      The GPU Mailbox assumes that the MMU is enabled, so we need to do this first.

    MMUManager::Initialize();

    //  We have not set the current board type yet, do so now.
    //      This should only happen once very early in OS initialization.
    //
    //  Device intialization is a two-step process: first we have to create the hardware random number generator (HWRNG)
    //    and then we can register the devices for the platform. The HWRNG is used to seed the software RNGs, which are
    //    used to generate UUIDs for the devices.  After that the kernel reaches the HWRNG only through its EL0 driver,
    //    behind the "HWRNG" entity (devices/rng_proxy.h).

    minstd::unique_ptr<DeviceRegistrar> device_registrar;

    switch (__hw_board_type)
    {
        case RPI_BOARD_ENUM_RPI3:
        {
            __platform_info = static_new<RPI3PlatformInfo>();
            __exception_manager = static_new<BCM2837ExceptionManager>();
            device_registrar = dynamic_new<RPi3DeviceRegistrar>();

            break;
        }

        case RPI_BOARD_ENUM_RPI4:
        {
            __platform_info = static_new<RPI4PlatformInfo>();
            __exception_manager = static_new<BCM2711ExceptionManager>();
            device_registrar = dynamic_new<RPi4DeviceRegistrar>();

            break;
        }

        case RPI_BOARD_ENUM_RPI5:
        {
            __platform_info = static_new<RPI5PlatformInfo>();
            __exception_manager = static_new<RPI5ExceptionManager>();
            device_registrar = dynamic_new<RPi5DeviceRegistrar>();
        
            break;
        }

        //  If we do not identify the correct board, then park the core.

        default:
            ParkCore();
            break;
    }

    //  Before the memory manager exists, so none of the blob's pages has been handed out yet.

    CaptureFirmwareDeviceTree(__platform_info->GetMemorySizeInBytes());

    auto hw_rng = device_registrar->CreateHardwareRNG();
    const bool hardware_rng_present = (hw_rng != nullptr);

    //  If HW RNG is not available (e.g. QEMU), fall back to a SW RNG seeded from the CPU timer and board serial number

    if (hw_rng == nullptr)
    {
        uint64_t ticks = PhysicalTimer::CurrentTicks();
        uint64_t serial = __platform_info->GetBoardSerialNumber();
        hw_rng = static_new<xoroshiro_random_device>(
            minstd::xoroshiro128_plus_plus::seed_type(ticks ^ 0x9E3779B97F4A7C15ULL,
                                                      serial ^ 0x6A09E667F3BCC908ULL));
    }

    SeedSecureRandom(*hw_rng);

    //  Seed UUID generation before entities/tasks are created on additional cores.

    UUID::SeedRNG(88172645463325252ULL);

    //  Initialize the platform software RNGs from the HW RNG

    InitializeSWRandomNumberGenerators(MurmurHash64ASeed(((uint64_t)((*hw_rng)()) << 32) | (*hw_rng)()),
                                       minstd::xoroshiro128_plus_plus::seed_type(((uint64_t)((*hw_rng)()) << 32) | (*hw_rng)(),
                                                                                  ((uint64_t)((*hw_rng)()) << 32) | (*hw_rng)()));

    //  We have the RNGs setup - now register the devices for the platform

    const ConsoleSetting console_setting = KernelCommandLine::Console();

    device_registrar->RegisterDevices(console_setting.baud_rate_);
    RegisterScreen();

    //  From here the kernel leaves the hardware RNG, the console UART and the SD card to their EL0 drivers.

    RegisterRandomNumberGenerator(hardware_rng_present, *hw_rng);
    PrepareSDCardPins();
    PrepareWiFi();

    if (!RegisterConsole())
    {
        LogFatal("The board registered no serial UART for the console\n");
        ParkCore();
    }

    //  Setup the console, and if it fails, park the core -- we cannot continue without a console.

    if (!SetupSerialConsole())
    {
        LogFatal("The serial console could not be set up\n");
        ParkCore();
    }

    //  The statistics database lives in the static heap with a fixed capacity.  Register the statistics recorded
    //      during static initialisation -- device registration included -- while this is still the only core
    //      running: it must happen before the task manager starts the other cores.

    const system_stats::SystemStatisticsDB::StatsDBResultCodes statistics_db_result = system_stats::GetSystemStatisticsDB().Initialize(__os_static_heap_resource);

    if (statistics_db_result != system_stats::SystemStatisticsDB::StatsDBResultCodes::SUCCESS)
    {
        LogError("System statistics database could not be initialized: result %u\n", static_cast<uint32_t>(statistics_db_result));
    }
    else
    {
        system_stats::StaticRegistrationSummary statistics_registration_summary;

        const system_stats::SystemStatisticsDB::StatsDBResultCodes statistics_registration_result = system_stats::RegisterStaticStatistics(system_stats::GetSystemStatisticsDB(), statistics_registration_summary);

        if (statistics_registration_result != system_stats::SystemStatisticsDB::StatsDBResultCodes::SUCCESS)
        {
            LogError("System statistics registration failed: result %u, %u registered, %u duplicate ids (first %u), %u failed\n",
                     static_cast<uint32_t>(statistics_registration_result), statistics_registration_summary.registered_count_, statistics_registration_summary.duplicate_count_,
                     statistics_registration_summary.first_duplicate_id_, statistics_registration_summary.failed_count_);
        }
    }

    //  Tee the serial console and the screen together if both are available,
    //      and set the standard streams to the tee.

    auto console_lookup = GetOSEntityRegistry().GetEntityByAlias<CharacterIODevice>("CONSOLE");
    auto frame_buffer_lookup = GetOSEntityRegistry().GetEntityByAlias<CharacterIODevice>("HDMI");

    if (!console_lookup.Failed() && !frame_buffer_lookup.Failed())
    {
        CharacterIODevice &serial_console = *console_lookup;

        auto tee = make_static_unique<TeeCharacterIODevice>(serial_console, *frame_buffer_lookup, "STDOUT_TEE");

        CharacterIODevice *tee_ptr = tee.get();

        GetOSEntityRegistry().AddEntity(tee);

        SetStandardOutput(tee_ptr);
    }

    if (!hardware_rng_present)
    {
        printf("WARNING: no hardware random number generator: random numbers, keys included, can be guessed\n");
    }

    ReportConsoleSetting(console_setting, console_lookup.Failed() ? 0 : console_lookup->LineSpeed());
    ReportScreen();

    //  Initialize the memory manager

    auto memory_manager = make_static_unique<MemoryManager>(__platform_info->GetMemorySizeInBytes(),
                                                            __platform_info->GetMMIOBase());

    __memory_manager = memory_manager.get();

    GetOSEntityRegistry().AddEntity(memory_manager);

    //  Initialize the exception manager

    GetExceptionManager().Initialize();

    //  Mark the platform as initialized

    __platform_initialized = true;
}

//
//  Getters for platform globals
//

const PlatformInfo &GetPlatformInfo()
{
    return *__platform_info;
}

ExceptionManager &GetExceptionManager()
{
    return *__exception_manager;
}

MemoryManager &GetMemoryManager()
{
    return *__memory_manager;
}
