// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  What the command line may see of other programs, by its signature and its right to inspect.  hello.bin tests what an unsigned
//      program can't.

#include <string_view>

#include "commands.h"
#include "inspect.h"
#include "sd_card.h"
#include "test_support.h"
#include "user_statistics.h"

namespace
{
    //  Not a user address, nor one the kernel would copy through for a program.

    constexpr uint64_t KERNEL_ADDRESS = 0xFFFFFF8000000000;

    uint32_t ProcessOf(minstd::string_view program)
    {
        uint32_t process = 0;

        InspectEach<ProgramInformation>(INSPECT_PROGRAMS, [&](const ProgramInformation &entry)
                                        { process = (TextOf(entry.name_) == program) ? entry.process_id_ : process; });

        return process;
    }

    //  How often sc_FindProcess() finds 'process' under the path, or 0 if the order is wrong.

    uint32_t TimesFound(const char *path, uint32_t process)
    {
        uint32_t times = 0;
        uint32_t found = 0;

        for (uint32_t after = 0; sc_FindProcess(path, after, &found) == USER_STATISTIC_SUCCESS; after = found)
        {
            if (found <= after)
            {
                return 0;
            }

            times += (found == process) ? 1 : 0;
        }

        return times;
    }
} // namespace

void TestRights(cli::CommandParser &, Session &session)
{
    TestRun run(session);

    const uint32_t driver = ProcessOf("sd-card");
    uint32_t process = 0;

    run.Check(driver != 0, "the SD card's driver isn't running");

    //  From the boot bundle, or from the card once it has been swapped.

    run.Check(TimesFound("bundle:sd-card", driver) + TimesFound("drivers/sd_card.drv", driver) == 1, "the SD card's driver was not found by its file");
    run.Check(sc_FindProcess("no-such-file.drv", 0, &process) == USER_STATISTIC_NOT_FOUND, "a process was found for a file that doesn't exist");
    run.Check(sc_FindProcess("", 0, &process) == USER_STATISTIC_INVALID_ARGUMENT, "an empty path was not refused");
    run.Check(sc_FindProcess(reinterpret_cast<const char *>(KERNEL_ADDRESS), 0, &process) == USER_STATISTIC_INVALID_ARGUMENT, "a path in the kernel was not refused");
    run.Check(sc_FindProcess("bundle:console", 0, reinterpret_cast<uint32_t *>(KERNEL_ADDRESS)) != USER_STATISTIC_SUCCESS, "a result into the kernel was not refused");

    UserStatisticRecord record = {};

    if (run.Check((sc_ReadStatistic(driver, SD_CARD_IO_FAILURES_STATISTIC, &record) == USER_STATISTIC_SUCCESS) && (record.process_id_ == driver) &&
                      (sc_FindStatistic(driver, "emmc", "io_failures", &record) == USER_STATISTIC_SUCCESS) && (record.id_ == SD_CARD_IO_FAILURES_STATISTIC),
                  "a public statistic of the SD card's driver was not read"))
    {
        run << "  public statistic read\n";
    }

    run.End("rights test");
}
