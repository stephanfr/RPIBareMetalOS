// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  What a client of the filesystem service may do, by the attributes of filesystem.h.  Pure: the service says which folders a path
//      goes through, and where the folders of the client's scopes are.

#include <stddef.h>
#include <stdint.h>

#include <array>
#include <optional>
#include <string_view>

#include "client_scopes.h"
#include "filesystem.h"

struct FileRights
{
    static bool Understands(const ScopeAttribute &attribute)
    {
        return attribute.Is(FILESYSTEM_SCOPE_READ, PROGRAM_VALUE_NONE) || attribute.Is(FILESYSTEM_SCOPE_WRITE, PROGRAM_VALUE_NONE) ||
               attribute.Is(FILESYSTEM_SCOPE_PATH, PROGRAM_VALUE_TEXT) || attribute.Is(FILESYSTEM_SCOPE_VOLUME, PROGRAM_VALUE_NUMBER) ||
               attribute.Is(FILESYSTEM_SCOPE_OPEN_FILES, PROGRAM_VALUE_NUMBER) || attribute.Is(FILESYSTEM_SCOPE_SYSTEM_FILES, PROGRAM_VALUE_NONE);
    }
};

//  One line of the client's.  Without a path it allows nothing.

struct FileScope
{
    bool read_ = false;
    bool write_ = false;
    bool system_files_ = false;
    bool one_path_ = true;
    uint64_t volume_ = FILESYSTEM_BOOT_VOLUME;
    uint64_t open_files_ = UINT64_MAX;
    minstd::string_view path_;

    static FileScope From(const ScopeLine &line)
    {
        FileScope scope;

        line.ForEach([&scope](const ScopeAttribute &attribute)
                     {
                         if (attribute.Is(FILESYSTEM_SCOPE_READ))
                         {
                             scope.read_ = true;
                         }
                         else if (attribute.Is(FILESYSTEM_SCOPE_WRITE))
                         {
                             scope.write_ = true;
                         }
                         else if (attribute.Is(FILESYSTEM_SCOPE_SYSTEM_FILES))
                         {
                             scope.system_files_ = true;
                         }
                         else if (attribute.Is(FILESYSTEM_SCOPE_VOLUME))
                         {
                             scope.volume_ = attribute.number_;
                         }
                         else if (attribute.Is(FILESYSTEM_SCOPE_OPEN_FILES))
                         {
                             scope.open_files_ = attribute.number_;
                         }
                         else if (attribute.Is(FILESYSTEM_SCOPE_PATH))
                         {
                             scope.one_path_ = scope.path_.empty();
                             scope.path_ = minstd::string_view(attribute.text_, attribute.text_length_);
                         }
                     });

        return scope;
    }

    //  Two paths on one line could be read as either, so they give neither.

    bool IsFor(uint32_t volume) const
    {
        return (volume_ == volume) && one_path_ && !path_.empty();
    }
};

inline bool MayUseVolume(const ClientScopes &client, uint32_t volume)
{
    return client.AnyLine([volume](const ScopeLine &line) { return FileScope::From(line).IsFor(volume); });
}

//  Follows a path from the root, one folder at a time, and says what the client may do where it has come to.  Folders are compared by
//      their first cluster, so neither another case nor a short name makes one look like another.
//
//      FolderCheck check(client, volume, [&](minstd::string_view path) { return <its first cluster, or nothing> });
//      check.Enter(root);  check.Enter(folder); ...
//      if (check.Allows({.writes_ = true, .item_ = true})) { ...a file or folder in it may be changed... }

struct FolderUse
{
    bool writes_ = false;
    bool item_ = false;                 //  of something in the folder, by its name: else only the folder's listing
    uint32_t open_files_ = 0;           //  that the client would have, if this is to open one
};

class FolderCheck
{
public:
    using folder_location = minstd::optional<uint32_t>;

    template <typename Locate>
    FolderCheck(const ClientScopes &client, uint32_t volume, Locate &&locate)
        : client_(client),
          volume_(volume)
    {
        bool system_matters = false;
        size_t line = 0;

        client.AnyLine([&](const ScopeLine &scope_line)
                       {
                           const FileScope scope = FileScope::From(scope_line);

                           if (scope.IsFor(volume) && (line < folders_.size()))
                           {
                               folders_[line] = locate(scope.path_);
                               system_matters = system_matters || !scope.system_files_;
                           }

                           line++;
                           return false;
                       });

        if (system_matters && (volume == FILESYSTEM_BOOT_VOLUME))
        {
            for (size_t i = 0; i < SYSTEM_FOLDERS.size(); i++)
            {
                system_folders_[i] = locate(SYSTEM_FOLDERS[i]);
            }
        }
    }

    //  The root first, then each folder in the last one.

    void Enter(uint32_t folder)
    {
        depth_++;

        for (size_t i = 0; i < folders_.size(); i++)
        {
            inside_[i] = inside_[i] || (folders_[i] && (*folders_[i] == folder));
        }

        for (const folder_location &system : system_folders_)
        {
            in_system_ = in_system_ || (system && (*system == folder));
        }
    }

    bool Allows(const FolderUse &use) const
    {
        //  What the firmware and the kernel load is in the root, by many names, and more are read if they are there.

        const bool system = (volume_ == FILESYSTEM_BOOT_VOLUME) && (in_system_ || (use.item_ && (depth_ == 1)));
        size_t line = 0;

        return client_.AnyLine([&](const ScopeLine &scope_line)
                               {
                                   const size_t index = line++;

                                   if ((index >= inside_.size()) || !inside_[index])
                                   {
                                       return false;
                                   }

                                   const FileScope scope = FileScope::From(scope_line);

                                   return (scope.write_ || (scope.read_ && !use.writes_)) && (scope.system_files_ || !system) && (use.open_files_ <= scope.open_files_);
                               });
    }

private:
    static constexpr minstd::array<minstd::string_view, 6> SYSTEM_FOLDERS = {"/drivers", "/services", "/apps", "/modules", "/firmware", "/overlays"};

    const ClientScopes &client_;
    const uint32_t volume_;
    uint32_t depth_ = 0;
    bool in_system_ = false;
    minstd::array<folder_location, PROGRAM_RECORD_MAX_ENTRIES> folders_ = {};
    minstd::array<bool, PROGRAM_RECORD_MAX_ENTRIES> inside_ = {};
    minstd::array<folder_location, SYSTEM_FOLDERS.size()> system_folders_ = {};
};
