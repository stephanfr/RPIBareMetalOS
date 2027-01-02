// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  The program manager: a kernel task that runs the system's EL0 programs, its drivers and services (services/system_program.h), each
//      as a process with the grants of its signed file.  It restarts one that exits, after a delay that doubles with each exit in quick succession.  A program is never
//      expected to exit, so every exit is logged as an error.  The call it held fails.  Others wait for its successor, up
//      to 4 s, unless its delay has grown to 1 s or more: then they fail.  Calls to a program that is starting for the
//      first time wait in the same way.
//
//  A restart waits for the reaper to release the dead program's devices and channels, so the new process can open them.
//      A program is stopped or restarted by killing it (TaskManager::KillTask()), so one that hangs at EL0 still goes.

//  The system's own programs are known here, as the kernel starts or calls them.  Any other driver or service is found on the card, in
//      /drivers or /services, before the first program from there starts (services/program_finder.h), or later when it is loaded by name.  Its file tells
//      all there is to know, and RegisterProgram() adds it until the next boot.  From then on all are run alike.

//  SwapProgram() replaces a running program with a new process, and no call to it fails.  The new one starts and gets ready
//      while the old one serves; then callers are parked, the old one hands over (uapi/program_swap.h) and the new one
//      takes its devices and channels.  If the new one isn't ready in time, or the old one doesn't hand over, the old
//      one serves on.  What the old one passes on, such as its clients' open files, is kept here for the new one.  Past that point a failure restarts the program, with callers parked for at most 2 s in all.
//      A device that a new driver must find reset, the WiFi chip or USB controller, is power-cycled between the two: calls
//      still wait, but the link or the devices on the bus are lost, and come back as after a restart.
//
//  The drivers of the console, the screen and the SD card, the filesystem service and the command line start from the boot bundle
//      (services/boot_bundle.h), and the system halts if one is missing or refused, but for the screen's.  The others start from their files on
//      the boot partition, a driver's in /drivers and a service's in /services, and one that is wanted before the partition is mounted waits for it.  The file is kept in memory, for restarts.
//
//  A swap reads the file on the boot partition, for the bundle's programs too.  Restarts are then from that one until the program is
//      stopped, or for the bundle's until the system is.  If it differs from the old one and exits three times within 30 s
//      of each start, or fails to take over, the program goes back to the old one.  The file on the partition stays as it is, so a
//      start from there, at the next boot for one, runs the new one again.

#include <stdint.h>

#include <optional>
#include <result>
#include <string_view>

#include "services/program_file.h"
#include "task/channel_registry.h"

namespace task
{
    class TaskImpl;
}

typedef enum class ProgramId : uint32_t
{
    HW_RNG,                 //  started at boot when the board's hardware RNG works
    CONSOLE,                //  the console UART; always started at boot
    VIDEO,                  //  the screen, on which it draws the console's text; started at boot when there is a framebuffer
    SD_CARD,                //  the SD card; always started at boot, and the filesystem service waits for it
    WIFI,                   //  the WiFi chip on the Pi 4 and Pi 5; started by `wifi start`, its power cycled first
    USB,                    //  the Pi 3's USB host; started at boot where the board has one, its controller power-cycled first
    FILESYSTEM,             //  the SD card's files; always started at boot, and the kernel reads files through it
    NETWORK,                //  the TCP/IP stack, on the NICs' frames; always started at boot
    CLI,                    //  the command line, which serves no channel; started last at boot

    SYSTEM_COUNT,           //  from here on, those found on the card, in the order that they were registered

    NONE = UINT32_MAX
} ProgramId;

typedef enum class ProgramState : uint32_t
{
    STOPPED = 0,
    RUNNING,
    RESTART_PENDING,        //  exited, and waiting out its delay
    REFUSED,                //  its file is missing, or the kernel won't run it (services/program_file.h): down until it is started again
    NO_DEVICE,              //  stopped, and this board lacks its device
} ProgramState;

struct ProgramStatus
{
    const char *name;
    ProgramKind kind;
    ProgramState state;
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

minstd::optional<ProgramId> FindProgram(minstd::string_view name);

//  Each id is below this.

uint32_t NumberOfPrograms();

typedef enum class RegisterProgramResultCodes : uint32_t
{
    SUCCESS = 0,
    NAME_TAKEN,
    CHANNEL_TAKEN,
    DEVICE_TAKEN,
    NO_MEMORY,
} RegisterProgramResultCodes;

minstd::string_view ToString(RegisterProgramResultCodes code);

using RegisterProgramResult = minstd::value_result<RegisterProgramResultCodes, ProgramId>;

//  Adds the program of a file that has been checked, and the channels that it serves.  'file' is the path it starts from.  It doesn't start it.
//      Task context.

RegisterProgramResult RegisterProgram(const NewProgramFile &program, minstd::string_view file);

//  Whether it is to run from the start of the system on, and this board has its device.

bool StartsAtBoot(ProgramId id);

//  Whether one of the system's own programs is started from, or swapped for, 'file'.

bool IsSystemProgramsFile(minstd::string_view file);

//  Forks the manager task, which starts the programs marked to start at boot.  Once, after the task manager starts.

bool StartProgramManager();

//  Wanted programs run, and are restarted when they exit.  A program no longer wanted is killed and stays down.

void StartProgram(ProgramId id);
void StopProgram(ProgramId id);

//  Kills a running program so it starts again, after the usual delay: for a proxy whose call timed out on a program that
//      has presumably hung.  Ignored while the program is being swapped.

void RestartProgram(ProgramId id);

//  The same for the program that serves the channel.

void RestartServer(ChannelId channel);

//  Asks for the swap; ProgramStatus counts how it ends.  False if the program isn't running.  A new version whose record names
//      another state layout (state_layout_) is refused, unless the state is dropped: clients then lose what the old program
//      kept for them.

typedef enum class SwapState : uint32_t
{
    PASS_ON = 0,
    DROP,
} SwapState;

bool SwapProgram(ProgramId id, SwapState state = SwapState::PASS_ON);

#ifdef WITH_TESTS

//  The program's next process is loaded from 'file', a literal, and only that one.

void SetNextProgramFile(ProgramId id, minstd::string_view file);

#endif

ProgramStatus GetProgramStatus(ProgramId id);

const char *ToString(ProgramState state);

//  The reaper has released 'process_id''s resources.

void NotifyProcessReleased(uint32_t process_id);

//  The file of 'task', the caller, is missing or was refused, and the task is about to exit.

void NotifyProgramRefused(const task::TaskImpl &task);

//  A program's process has a file for the manager to keep.

void NotifyProgramLoaded();

//  Waits, for a limited time, until the boot bundle's programs serve, but for the screen's driver.  False if one doesn't, which leaves the manager trying to
//      restart it.  Doesn't return if one is refused.

bool AwaitBundlePrograms();

//  Programs on the boot partition can start.

void NotifyBootFilesystemServed();

//  A new program has let the parked callers in.

void NotifyProgramServing();

//  The system calls of uapi/program_swap.h, for 'task', the caller.  DRIVER_* results.

int TakeOverProgram(task::TaskImpl &task);
int HandOverProgram(task::TaskImpl &task);

//  'state' is an address in the caller.  TakeProgramState() gives a length of 0 when nothing is left.

int PassProgramState(task::TaskImpl &task, uint64_t state, uint64_t length, bool append);
int TakeProgramState(task::TaskImpl &task, uint64_t state, uint64_t capacity, uint64_t &length);
