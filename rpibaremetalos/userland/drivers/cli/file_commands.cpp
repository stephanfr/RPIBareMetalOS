// Copyright 2024 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The commands on the SD card's directories and files.

#include <format>

#include "card_volume.h"
#include "commands.h"

namespace
{
    using cli::CommandParser;
    using minstd::string_view;

    constexpr uint32_t MAX_VOLUMES = 32;

    minstd::fixed_string<8> AttributeLetters(uint32_t attributes)
    {
        static constexpr char LETTERS[] = {'R', 'H', 'S', 'L', 'D', 'A'};    //  FAT's, from bit 0

        minstd::fixed_string<8> text;

        for (uint32_t bit = 0; bit < sizeof(LETTERS); bit++)
        {
            text.push_back(((attributes >> bit) & 1) != 0 ? LETTERS[bit] : '.');
        }

        return text;
    }

    string_view Extension(string_view name)
    {
        for (size_t i = name.length(); i > 1; i--)
        {
            if (name[i - 1] == '.')
            {
                return name.substr(i);
            }
        }

        return {};
    }

    void ChangeOne(CommandParser &parser, Session &session, VolumeResultCode (CardVolume::*change)(string_view path) const, string_view what)
    {
        const char *name = parser.NextToken();

        if (name == nullptr)
        {
            session << "Incomplete Command\n";
            return;
        }

        const VolumeResultCode changed = (session.volume_.*change)(session.PathTo(string_view(name)));

        if (changed != VolumeResultCode::SUCCESS)
        {
            line_buffer line;

            session << minstd::format(line, "Unable to {} '{}': {}\n", what, name, ToString(changed));
        }
    }

    void Rename(CommandParser &parser, Session &session, VolumeResultCode (CardVolume::*rename)(string_view path, string_view new_name) const, string_view what)
    {
        const char *name = parser.NextToken();
        const char *new_name = parser.NextToken();

        if ((name == nullptr) || (new_name == nullptr))
        {
            session << "Incomplete Command\n";
            return;
        }

        const VolumeResultCode renamed = (session.volume_.*rename)(session.PathTo(string_view(name)), string_view(new_name));

        if (renamed != VolumeResultCode::SUCCESS)
        {
            line_buffer line;

            session << minstd::format(line, "Unable to rename {} '{}' to '{}': {}\n", what, name, new_name, ToString(renamed));
        }
    }
} // namespace

void CreateDirectory(CommandParser &parser, Session &session)
{
    ChangeOne(parser, session, &CardVolume::CreateDirectory, "create directory");
}

void CreateFile(CommandParser &parser, Session &session)
{
    ChangeOne(parser, session, &CardVolume::CreateFile, "create file");
}

void DeleteDirectory(CommandParser &parser, Session &session)
{
    ChangeOne(parser, session, &CardVolume::DeleteDirectory, "delete directory");
}

void DeleteFile(CommandParser &parser, Session &session)
{
    ChangeOne(parser, session, &CardVolume::DeleteFile, "delete file");
}

void RenameDirectory(CommandParser &parser, Session &session)
{
    Rename(parser, session, &CardVolume::RenameDirectory, "directory");
}

void RenameFile(CommandParser &parser, Session &session)
{
    Rename(parser, session, &CardVolume::RenameFile, "file");
}

void ChangeFilesystem(CommandParser &parser, Session &session)
{
    line_buffer line;

    const char *wanted = parser.NextToken();

    if (wanted == nullptr)
    {
        session << "Incomplete Command\n";
        return;
    }

    for (uint32_t number = 0; number < MAX_VOLUMES; number++)
    {
        const CardVolume volume(number);
        const CardVolume::NameResult name = volume.Name();

        if (!name)
        {
            break;
        }

        if (*name == wanted)
        {
            session.volume_ = volume;
            session.directory_ = "/";
            session << minstd::format(line, "Filesystem changed to '{}'\n", *name);
            return;
        }
    }

    session << minstd::format(line, "Filesystem {} not found\n", wanted);
}

void ChangeDirectory(CommandParser &parser, Session &session)
{
    const char *name = parser.NextToken();

    if (name == nullptr)
    {
        session << "Incomplete Command\n";
        return;
    }

    const Session::path_type path = session.PathTo(string_view(name));

    if (const VolumeResultCode found = session.volume_.FindDirectory(path); found != VolumeResultCode::SUCCESS)
    {
        line_buffer line;

        session << minstd::format(line, "Directory '{}' not found: {}\n", name, ToString(found));
        return;
    }

    session.directory_ = path;
}

void ListDirectory(CommandParser &parser, Session &session)
{
    line_buffer line;

    const char *name = parser.NextToken();
    const Session::path_type path = (name == nullptr) ? session.directory_ : session.PathTo(string_view(name));

    if (const VolumeResultCode found = session.volume_.FindDirectory(path); found != VolumeResultCode::SUCCESS)
    {
        session << minstd::format(line, "Error getting directory listing: {}\n", ToString(found));
        return;
    }

    session << "Directory Listing for " << path << "\n";

    const VolumeResultCode visited = session.volume_.VisitDirectory(path, [&line, &session](const VolumeEntry &entry)
    {
        session << minstd::format(line, "{} {:<9} {} {}\n", AttributeLetters(entry.attributes_), entry.size_, entry.name_, Extension(entry.name_));
    });

    if (visited != VolumeResultCode::SUCCESS)
    {
        session << minstd::format(line, "Error visiting directory listing: {}\n", ToString(visited));
    }
}

void ListFilesystems(CommandParser &, Session &session)
{
    line_buffer line;

    for (uint32_t number = 0; number < MAX_VOLUMES; number++)
    {
        const CardVolume::NameResult name = CardVolume(number).Name();

        if (name)
        {
            session << minstd::format(line, "Filesystem: '{}'\n", *name);
            continue;
        }

        if ((number == 0) || (name.error() != VolumeResultCode::NO_SUCH_VOLUME))
        {
            session << minstd::format(line, "No filesystems available: {}\n", ToString(name.error()));
        }

        return;
    }
}
