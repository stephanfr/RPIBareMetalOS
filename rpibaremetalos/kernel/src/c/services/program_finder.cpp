// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "services/program_finder.h"

#include <chrono>
#include <fixed_string>

#include "devices/log.h"
#include "devices/physical_timer.h"
#include "filesystem/boot_file.h"
#include "services/kept_program_file.h"
#include "services/program_file.h"
#include "signing_keys.h"
#include "task/user_binary_loader.h"

namespace
{
    using minstd::string_view;
    using minstd::chrono::milliseconds;

    using boot_path = minstd::fixed_string<MAX_FILENAME_LENGTH>;

    constexpr milliseconds BOOT_LIMIT(10000);

    struct Folder
    {
        ProgramKind kind_;
        string_view path_;                      //  as the filesystem service has it
        string_view prefix_;                    //  of a file in it, as the program manager has it
        string_view extension_;
    };

    constexpr Folder FOLDERS[] = {{.kind_ = ProgramKind::DRIVER, .path_ = "/drivers", .prefix_ = "drivers/", .extension_ = ".drv"},
                                  {.kind_ = ProgramKind::SERVICE, .path_ = "/services", .prefix_ = "services/", .extension_ = ".svc"}};

    string_view ViewOf(const minstd::string &text)
    {
        return string_view(text.data(), text.length());
    }

    //  Cut off if too long, which then names no file.

    boot_path PathOf(const Folder &folder, string_view name)
    {
        boot_path path(folder.prefix_.data(), folder.prefix_.length());

        path.append(name.data(), minstd::min(name.length(), path.max_size() - path.length()));

        return path;
    }

    LoadNewProgramResult Refused(string_view reason)
    {
        return {minstd::unexpected(LoadNewProgramResultCodes::REFUSED), reason};
    }

    string_view FileOf(string_view path)
    {
        size_t start = 0;

        for (size_t i = 0; i < path.length(); i++)
        {
            start = (path[i] == '/') ? i + 1 : start;
        }

        return string_view(path.data() + start, path.length() - start);
    }

    void FindIn(const Folder &folder, minstd::chrono::time_point<minstd::chrono::nanoseconds> deadline)
    {
        boot_file_name last;

        for (;;)
        {
            const BootFileNameResult next = NextBootFile(folder.path_, folder.extension_, ViewOf(last));

            if (!next)
            {
                if (next.error() != BootFileResultCode::NOT_FOUND)
                {
                    LogError("'%s' could not be searched for programs\n", folder.path_.data());
                }

                return;
            }

            last = *next;

            const boot_path path = PathOf(folder, ViewOf(last));

            if (IsSystemProgramsFile(ViewOf(path)))
            {
                continue;
            }

            if (PhysicalTimer::Now() >= deadline)
            {
                LogError("The search for programs took too long: '%s' and the rest were left out\n", path.c_str());
                return;
            }

            const LoadNewProgramResult loaded = LoadNewProgramFile(ViewOf(path), folder.kind_);

            if (loaded && StartsAtBoot(*loaded))
            {
                StartProgram(*loaded);
            }
        }
    }
} // namespace

void FindProgramsOnCard()
{
    const auto deadline = PhysicalTimer::Now() + BOOT_LIMIT;

    for (const Folder &folder : FOLDERS)
    {
        FindIn(folder, deadline);
    }
}

LoadNewProgramResult LoadNewProgram(string_view name, ProgramKind kind)
{
    for (const Folder &folder : FOLDERS)
    {
        if ((folder.kind_ == kind) && !name.empty() && (name.length() < PROGRAM_NAME_LENGTH))
        {
            return LoadNewProgramFile(ViewOf(PathOf(folder, ViewOf(FileNameOf(name, kind)))), kind);
        }
    }

    return minstd::unexpected(LoadNewProgramResultCodes::NOT_FOUND);
}

LoadNewProgramResult LoadNewProgramFile(string_view path, ProgramKind kind)
{
    const boot_path file_path(path.data(), path.length());
    const task::ProgramFileReadResult read = task::ReadProgramFile(file_path);

    if (!read)
    {
        if (read.result_code() == task::TaskResultCodes::USER_BINARY_NOT_FOUND)
        {
            return minstd::unexpected(LoadNewProgramResultCodes::NOT_FOUND);
        }

        return Refused("its file could not be read");
    }

    const auto refuse = [&file_path, kind](string_view reason)
    {
        LogError("%s refused: '%s': %s\n", ToString(kind).data(), file_path.c_str(), reason.data());
        return Refused(reason);
    };

    const NewProgramFileResult file = OpenNewProgramFile((*read)->bytes(), kind, {.keys_ = SIGNING_KEYS, .count_ = SIGNING_KEY_COUNT});

    if (!file)
    {
        return refuse(ToString(file.error()));
    }

    //  So that `driver load NAME` and a start of the system find the same file, and two files can't be for one program.

    if (ViewOf(FileNameOf(file->name_, kind)) != FileOf(path))
    {
        return refuse("its name isn't that of its file");
    }

    const RegisterProgramResult registered = RegisterProgram(*file, path);

    if (!registered)
    {
        return refuse(ToString(registered.error()));
    }

    return *registered;
}
