// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The driver manager: a kernel task that runs each EL0 driver as a service process with its capabilities, and
//      restarts one that exits, after a delay that doubles with each exit in quick succession.  A driver is never
//      expected to exit, so every exit is logged as an error.  The call it held fails.  Others wait for its successor, up
//      to 4 s, unless its delay has grown to 1 s or more: then they fail.  Calls to a driver that is starting for the
//      first time wait in the same way.
//
//  A restart waits for the reaper to release the dead driver's devices and channels, so the new process can open them.
//      A driver is stopped or restarted by killing it (TaskManager::KillTask()), so one that hangs at EL0 still goes.

//  SwapDriver() replaces a running driver with a new process, and no call to it fails.  The new one starts and gets ready
//      while the old one serves; then callers are parked, the old one hands over (uapi/driver_swap.h) and the new one
//      takes its devices and channels.  If the new one isn't ready in time, or the old one doesn't hand over, the old
//      one serves on.  What the old one passes on, such as its clients' open files, is kept here for the new one.  Past that point a failure restarts the driver, with callers parked for at most 2 s in all.
//      A device that a new driver must find reset, the WiFi chip or USB controller, is power-cycled between the two: calls
//      still wait, but the link or the devices on the bus are lost, and come back as after a restart.
//
//  The console's and SD card's drivers, the filesystem service and the command line start from the boot bundle
//      (services/boot_bundle.h), and the system halts if one is missing or refused.  The others start from files in
//      /drivers on the boot partition, and one that is wanted before the partition is mounted waits for it.  The file is kept in memory, for restarts.
//
//  A swap reads the file in /drivers, for the bundle's drivers too.  Restarts are then from that one until the driver is
//      stopped, or for the bundle's until the system is.  If it differs from the old one and exits three times within 30 s
//      of each start, or fails to take over, the driver goes back to the old one.  The file in /drivers stays as it is, so a
//      start from there, at the next boot for one, runs the new one again.

#include <stdint.h>

#include <optional>
#include <string_view>

#include "task/channel_registry.h"

namespace task
{
    class TaskImpl;
}

typedef enum class DriverId : uint32_t
{
    TEST_ECHO = 0,          //  hello.bin case 19; for testing, so not started at boot
    HW_RNG,                 //  started at boot when the board's hardware RNG works
    CONSOLE,                //  the console UART; always started at boot
    SD_CARD,                //  the SD card; always started at boot, and the filesystem service waits for it
    TEST_NIC,               //  a simulated NIC for `test net`; not started at boot
    WIFI,                   //  the WiFi chip on the Pi 4 and Pi 5; started by `wifi start`, its power cycled first
    USB,                    //  the Pi 3's USB host; started at boot where the board has one, its controller power-cycled first
    FILESYSTEM,             //  the SD card's files; always started at boot, and the kernel reads files through it
    NETWORK,                //  the TCP/IP stack, on the NICs' frames; always started at boot
    CLI,                    //  the command line, which serves no channel; started last at boot

    COUNT
} DriverId;

typedef enum class DriverState : uint32_t
{
    STOPPED = 0,
    RUNNING,
    RESTART_PENDING,        //  exited, and waiting out its delay
    REFUSED,                //  its file is missing, or the kernel won't run it (services/driver_file.h): down until it is started again
} DriverState;

struct DriverStatus
{
    const char *name;
    DriverState state;
    uint32_t process_id;            //  0 unless RUNNING
    uint32_t starts;
    uint32_t exits;
    uint32_t kills;
    uint32_t last_restart_delay_ms;
    uint32_t swaps;
    uint32_t failed_swaps;
    uint32_t rollbacks;
    uint32_t version;               //  of the file restarts are from; 0 before the first is known
    minstd::string_view last_swap_failure;
};

minstd::optional<DriverId> FindDriver(minstd::string_view name);

//  Forks the manager task, which starts the drivers marked to start at boot.  Once, after the task manager starts.

bool StartDriverManager();

//  Wanted drivers run, and are restarted when they exit.  A driver no longer wanted is killed and stays down.

void StartDriver(DriverId id);
void StopDriver(DriverId id);

//  Kills a running driver so it starts again, after the usual delay: for a proxy whose call timed out on a driver that
//      has presumably hung.  Ignored while the driver is being swapped.

void RestartDriver(DriverId id);

//  The same for the driver that serves the channel.

void RestartServer(ChannelId channel);

//  Asks for the swap; DriverStatus counts how it ends.  False if the driver isn't running.  A new version whose record names
//      another state layout (state_layout_) is refused, unless the state is dropped: clients then lose what the old driver
//      kept for them.

typedef enum class SwapState : uint32_t
{
    PASS_ON = 0,
    DROP,
} SwapState;

bool SwapDriver(DriverId id, SwapState state = SwapState::PASS_ON);

//  For testing: hello.bin's case 19 flags for the next process of the test-echo driver, and only that one.

void SetTestEchoFlags(unsigned long flags);

//  The same for the file it is loaded from.

typedef enum class TestEchoFile : uint32_t
{
    GENUINE = 0,
    ALTERED,                //  one byte changed after signing
    ANOTHER_DRIVERS,        //  genuine, but the hw-rng driver's
    MISSING,
    FAILING,                //  another version, which exits soon after it has taken over
} TestEchoFile;

void SetTestEchoFile(TestEchoFile file);

DriverStatus GetDriverStatus(DriverId id);

const char *ToString(DriverState state);

//  The reaper has released 'process_id''s resources.

void NotifyProcessReleased(uint32_t process_id);

//  The file of 'task', the caller, is missing or was refused, and the task is about to exit.

void NotifyDriverRefused(const task::TaskImpl &task);

//  A driver's process has a file for the manager to keep.

void NotifyDriverLoaded();

//  Waits, for a limited time, until the boot bundle's drivers serve.  False if one doesn't, which leaves the manager trying to
//      restart it.  Doesn't return if one is refused.

bool AwaitBundleDrivers();

//  Drivers on the boot partition can start.

void NotifyBootFilesystemServed();

//  A new driver has let the parked callers in.

void NotifyDriverServing();

//  The system calls of uapi/driver_swap.h, for 'task', the caller.  DRIVER_* results.

int TakeOverDriver(task::TaskImpl &task);
int HandOverDriver(task::TaskImpl &task);

//  'state' is an address in the caller.  TakeDriverState() gives a length of 0 when nothing is left.

int PassDriverState(task::TaskImpl &task, uint64_t state, uint64_t length, bool append);
int TakeDriverState(task::TaskImpl &task, uint64_t state, uint64_t capacity, uint64_t &length);
