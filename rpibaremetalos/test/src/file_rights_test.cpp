// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "../../userland/services/filesystem/file_rights.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <array>
#include <initializer_list>
#include <optional>
#include <string_view>

#include "uapi/channels.h"
#include "uapi/filesystem.h"
#include "uapi/program_record.h"

#include "fake_client_grants.h"
#include "record_builder.h"

namespace
{
    constexpr uint32_t CLIENT = 7;
    constexpr uint32_t BOOT = FILESYSTEM_BOOT_VOLUME;
    constexpr uint32_t OTHER = 1;
    constexpr uint32_t FARTHER = 7;

    constexpr uint32_t ROOT = 2;
    constexpr uint32_t DATA = 20;
    constexpr uint32_t LOGS = 21;
    constexpr uint32_t OTHER_FOLDER = 22;
    constexpr uint32_t DEEP = 23;
    constexpr uint32_t DRIVERS = 30;
    constexpr uint32_t DRIVERS_CHILD = 31;
    constexpr uint32_t SERVICES = 32;
    constexpr uint32_t SERVICES_CHILD = 33;
    constexpr uint32_t APPS = 34;
    constexpr uint32_t APPS_CHILD = 35;
    constexpr uint32_t MODULES = 36;
    constexpr uint32_t MODULES_CHILD = 37;
    constexpr uint32_t FIRMWARE = 38;
    constexpr uint32_t FIRMWARE_CHILD = 39;
    constexpr uint32_t OVERLAYS = 40;
    constexpr uint32_t OVERLAYS_CHILD = 41;
    constexpr uint32_t OTHER_ROOT = 100;
    constexpr uint32_t OTHER_DATA = 101;
    constexpr uint32_t OTHER_LOGS = 102;
    constexpr uint32_t OTHER_SERVICES = 103;

    struct FakeFolder
    {
        uint32_t volume_;
        minstd::string_view path_;
        uint32_t cluster_;
    };

    struct FakePath
    {
        minstd::string_view path_;
        uint32_t cluster_;
        uint32_t child_;
    };

    constexpr FakeFolder FOLDERS[] = {
        {.volume_ = BOOT, .path_ = "/", .cluster_ = ROOT},
        {.volume_ = BOOT, .path_ = "/data", .cluster_ = DATA},
        {.volume_ = BOOT, .path_ = "/data/logs", .cluster_ = LOGS},
        {.volume_ = BOOT, .path_ = "/data/other", .cluster_ = OTHER_FOLDER},
        {.volume_ = BOOT, .path_ = "/data/logs/deep", .cluster_ = DEEP},
        {.volume_ = BOOT, .path_ = "/drivers", .cluster_ = DRIVERS},
        {.volume_ = BOOT, .path_ = "/drivers/driver", .cluster_ = DRIVERS_CHILD},
        {.volume_ = BOOT, .path_ = "/services", .cluster_ = SERVICES},
        {.volume_ = BOOT, .path_ = "/services/app", .cluster_ = SERVICES_CHILD},
        {.volume_ = BOOT, .path_ = "/apps", .cluster_ = APPS},
        {.volume_ = BOOT, .path_ = "/apps/app", .cluster_ = APPS_CHILD},
        {.volume_ = BOOT, .path_ = "/modules", .cluster_ = MODULES},
        {.volume_ = BOOT, .path_ = "/modules/module", .cluster_ = MODULES_CHILD},
        {.volume_ = BOOT, .path_ = "/firmware", .cluster_ = FIRMWARE},
        {.volume_ = BOOT, .path_ = "/firmware/image", .cluster_ = FIRMWARE_CHILD},
        {.volume_ = BOOT, .path_ = "/overlays", .cluster_ = OVERLAYS},
        {.volume_ = BOOT, .path_ = "/overlays/one", .cluster_ = OVERLAYS_CHILD},
        {.volume_ = OTHER, .path_ = "/", .cluster_ = OTHER_ROOT},
        {.volume_ = OTHER, .path_ = "/data", .cluster_ = OTHER_DATA},
        {.volume_ = OTHER, .path_ = "/data/logs", .cluster_ = OTHER_LOGS},
        {.volume_ = OTHER, .path_ = "/services", .cluster_ = OTHER_SERVICES},
    };

    constexpr FakePath SYSTEM_PATHS[] = {
        {.path_ = "/drivers", .cluster_ = DRIVERS, .child_ = DRIVERS_CHILD},
        {.path_ = "/services", .cluster_ = SERVICES, .child_ = SERVICES_CHILD},
        {.path_ = "/apps", .cluster_ = APPS, .child_ = APPS_CHILD},
        {.path_ = "/modules", .cluster_ = MODULES, .child_ = MODULES_CHILD},
        {.path_ = "/firmware", .cluster_ = FIRMWARE, .child_ = FIRMWARE_CHILD},
        {.path_ = "/overlays", .cluster_ = OVERLAYS, .child_ = OVERLAYS_CHILD},
    };

    minstd::optional<uint32_t> LocateOn(uint32_t volume, minstd::string_view path)
    {
        for (const FakeFolder &folder : FOLDERS)
        {
            if ((folder.volume_ == volume) && (folder.path_ == path))
            {
                return folder.cluster_;
            }
        }

        return minstd::optional<uint32_t>{};
    }

    template <size_t N>
    bool AllowedIn(const ClientScopes &client, uint32_t volume, const minstd::array<uint32_t, N> &entered, const FolderUse &use)
    {
        FolderCheck check(client, volume, [volume](minstd::string_view path) { return LocateOn(volume, path); });

        for (uint32_t cluster : entered)
        {
            check.Enter(cluster);
        }

        return check.Allows(use);
    }

    class TestClient
    {
    public:
        explicit TestClient(const RecordBuilder &record)
        {
            grants_.Set(CLIENT, record.Entries());
            loaded_ = scopes_.Load<FileRights>(0, CLIENT);
        }

        bool Loaded() const
        {
            return loaded_;
        }

        const ClientScopes &Scopes() const
        {
            return scopes_;
        }

    private:
        FakeClientGrants grants_;
        ClientScopes scopes_;
        bool loaded_ = false;
    };

    bool Loads(const RecordBuilder &record)
    {
        return TestClient(record).Loaded();
    }

    //  The attributes of the record's one entry, as a line.

    ScopeLine FirstLine(RecordBuilder &record)
    {
        return ScopeLine(reinterpret_cast<const uint8_t *>(record.Record().entries_) + sizeof(ProgramRecordEntry),
                         static_cast<size_t>(record.Record().entries_size_) - sizeof(ProgramRecordEntry));
    }

    template <typename Visit>
    void ForEachWord(minstd::string_view list, Visit &&visit)
    {
        size_t start = 0;

        for (size_t i = 0; i <= list.length(); i++)
        {
            if ((i == list.length()) || (list[i] == ' '))
            {
                visit(list.substr(start, i - start));
                start = i + 1;
            }
        }
    }

    uint32_t ValueTypeOf(minstd::string_view name)
    {
        if (name == minstd::string_view(FILESYSTEM_SCOPE_PATH))
        {
            return PROGRAM_VALUE_TEXT;
        }

        if ((name == minstd::string_view(FILESYSTEM_SCOPE_VOLUME)) || (name == minstd::string_view(FILESYSTEM_SCOPE_OPEN_FILES)))
        {
            return PROGRAM_VALUE_NUMBER;
        }

        return PROGRAM_VALUE_NONE;
    }

    uint32_t SomeOtherType(uint32_t type)
    {
        return (type == PROGRAM_VALUE_NONE) ? PROGRAM_VALUE_NUMBER : PROGRAM_VALUE_NONE;
    }

    void AddAttribute(RecordBuilder &record, minstd::string_view name, uint32_t type)
    {
        if (type == PROGRAM_VALUE_TEXT)
        {
            record.Attribute(name, minstd::string_view("/data"));
        }
        else if (type == PROGRAM_VALUE_NUMBER)
        {
            record.Attribute(name, uint64_t{1});
        }
        else
        {
            record.Attribute(name);
        }
    }

    void ChannelLine(RecordBuilder &record)
    {
        record.Entry(PROGRAM_ENTRY_CHANNEL, CHANNEL_NAME_FILESYSTEM);
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(FileRightsTests)
    {};
#pragma GCC diagnostic pop

    TEST(FileRightsTests, FileScopeTakesEachAttributeAndItsDefaults)
    {
        RecordBuilder bare;
        ChannelLine(bare);

        const FileScope defaults = FileScope::From(FirstLine(bare));

        CHECK_TRUE(defaults.read_ == false);
        CHECK_TRUE(defaults.write_ == false);
        CHECK_TRUE(defaults.system_files_ == false);
        CHECK_TRUE(defaults.one_path_ == true);
        CHECK_EQUAL(uint64_t{FILESYSTEM_BOOT_VOLUME}, defaults.volume_);
        CHECK_EQUAL(uint64_t{UINT64_MAX}, defaults.open_files_);
        CHECK_TRUE(defaults.path_.empty());
        CHECK_FALSE(defaults.IsFor(BOOT));

        RecordBuilder every;
        ChannelLine(every);
        every.Attribute(FILESYSTEM_SCOPE_READ);
        every.Attribute(FILESYSTEM_SCOPE_WRITE);
        every.Attribute(FILESYSTEM_SCOPE_SYSTEM_FILES);
        every.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data/logs"));
        every.Attribute(FILESYSTEM_SCOPE_VOLUME, uint64_t{3});
        every.Attribute(FILESYSTEM_SCOPE_OPEN_FILES, uint64_t{8});

        const FileScope scope = FileScope::From(FirstLine(every));

        CHECK_TRUE(scope.read_ == true);
        CHECK_TRUE(scope.write_ == true);
        CHECK_TRUE(scope.system_files_ == true);
        CHECK_TRUE(scope.one_path_ == true);
        CHECK_EQUAL(uint64_t{3}, scope.volume_);
        CHECK_EQUAL(uint64_t{8}, scope.open_files_);
        CHECK_TRUE(scope.path_ == minstd::string_view("/data/logs"));
        CHECK_TRUE(scope.IsFor(3));
        CHECK_FALSE(scope.IsFor(BOOT));
    }

    TEST(FileRightsTests, FileScopeGivesNothingWithoutOnePathOnItsVolume)
    {
        RecordBuilder without_path;
        ChannelLine(without_path);
        without_path.Attribute(FILESYSTEM_SCOPE_READ);

        RecordBuilder empty_path;
        ChannelLine(empty_path);
        empty_path.Attribute(FILESYSTEM_SCOPE_READ);
        empty_path.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view());

        RecordBuilder two_paths;
        ChannelLine(two_paths);
        two_paths.Attribute(FILESYSTEM_SCOPE_READ);
        two_paths.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));
        two_paths.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data/logs"));

        RecordBuilder another_volume;
        ChannelLine(another_volume);
        another_volume.Attribute(FILESYSTEM_SCOPE_READ);
        another_volume.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));
        another_volume.Attribute(FILESYSTEM_SCOPE_VOLUME, uint64_t{OTHER});

        RecordBuilder one_path;
        ChannelLine(one_path);
        one_path.Attribute(FILESYSTEM_SCOPE_READ);
        one_path.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));

        CHECK_FALSE(FileScope::From(FirstLine(without_path)).IsFor(BOOT));
        CHECK_FALSE(FileScope::From(FirstLine(empty_path)).IsFor(BOOT));
        CHECK_FALSE(FileScope::From(FirstLine(two_paths)).IsFor(BOOT));
        CHECK_FALSE(FileScope::From(FirstLine(another_volume)).IsFor(BOOT));

        CHECK_TRUE(FileScope::From(FirstLine(one_path)).IsFor(BOOT));
        CHECK_TRUE(FileScope::From(FirstLine(another_volume)).IsFor(OTHER));
    }

    TEST(FileRightsTests, ReadAllowsListingAndReadingButNotWriting)
    {
        RecordBuilder reading;
        ChannelLine(reading);
        reading.Attribute(FILESYSTEM_SCOPE_READ);
        reading.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));

        RecordBuilder writing;
        ChannelLine(writing);
        writing.Attribute(FILESYSTEM_SCOPE_WRITE);
        writing.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));

        const minstd::array<uint32_t, 2> data = {ROOT, DATA};

        {
            const TestClient client(reading);

            CHECK_TRUE(client.Loaded());
            CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, data, {.writes_ = false, .item_ = false, .open_files_ = 0}));
            CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, data, {.writes_ = false, .item_ = true, .open_files_ = 1}));
            CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, data, {.writes_ = true, .item_ = false, .open_files_ = 0}));
            CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, data, {.writes_ = true, .item_ = true, .open_files_ = 1}));
        }

        {
            const TestClient client(writing);

            CHECK_TRUE(client.Loaded());
            CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, data, {.writes_ = true, .item_ = true, .open_files_ = 1}));
        }
    }

    TEST(FileRightsTests, WriteAllowsListingAndReadingAndWriting)
    {
        RecordBuilder record;
        ChannelLine(record);
        record.Attribute(FILESYSTEM_SCOPE_WRITE);
        record.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));

        const TestClient client(record);
        const minstd::array<uint32_t, 2> data = {ROOT, DATA};

        CHECK_TRUE(client.Loaded());
        CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, data, {.writes_ = false, .item_ = false, .open_files_ = 0}));
        CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, data, {.writes_ = false, .item_ = true, .open_files_ = 1}));
        CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, data, {.writes_ = true, .item_ = true, .open_files_ = 1}));
    }

    TEST(FileRightsTests, NeitherReadNorWriteAllowsAnything)
    {
        RecordBuilder only_path;
        ChannelLine(only_path);
        only_path.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));

        RecordBuilder reading;
        ChannelLine(reading);
        reading.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));
        reading.Attribute(FILESYSTEM_SCOPE_READ);

        const minstd::array<uint32_t, 2> data = {ROOT, DATA};

        {
            const TestClient client(only_path);

            CHECK_TRUE(client.Loaded());
            CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, data, {.writes_ = false, .item_ = false, .open_files_ = 0}));
            CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, data, {.writes_ = false, .item_ = true, .open_files_ = 1}));
            CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, data, {.writes_ = true, .item_ = true, .open_files_ = 1}));
        }

        {
            const TestClient client(reading);

            CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, data, {.writes_ = false, .item_ = false, .open_files_ = 0}));
        }
    }

    TEST(FileRightsTests, ScopeReachesItsFolderAndNotItsParentOrSibling)
    {
        RecordBuilder record;
        ChannelLine(record);
        record.Attribute(FILESYSTEM_SCOPE_WRITE);
        record.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data/logs"));

        const TestClient client(record);

        const minstd::array<uint32_t, 1> root = {ROOT};
        const minstd::array<uint32_t, 2> data = {ROOT, DATA};
        const minstd::array<uint32_t, 3> sibling = {ROOT, DATA, OTHER_FOLDER};
        const minstd::array<uint32_t, 3> logs = {ROOT, DATA, LOGS};
        const minstd::array<uint32_t, 4> below = {ROOT, DATA, LOGS, DEEP};

        CHECK_TRUE(client.Loaded());
        CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, root, {.writes_ = false, .item_ = false, .open_files_ = 0}));
        CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, data, {.writes_ = false, .item_ = false, .open_files_ = 0}));
        CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, sibling, {.writes_ = false, .item_ = false, .open_files_ = 0}));
        CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, sibling, {.writes_ = true, .item_ = true, .open_files_ = 1}));
        CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, logs, {.writes_ = false, .item_ = false, .open_files_ = 0}));
        CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, logs, {.writes_ = true, .item_ = true, .open_files_ = 1}));
        CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, below, {.writes_ = true, .item_ = true, .open_files_ = 1}));
    }

    TEST(FileRightsTests, ScopeOfAnotherVolumeAllowsNothingHere)
    {
        RecordBuilder boot_scope;
        ChannelLine(boot_scope);
        boot_scope.Attribute(FILESYSTEM_SCOPE_READ);
        boot_scope.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));

        RecordBuilder other_scope;
        ChannelLine(other_scope);
        other_scope.Attribute(FILESYSTEM_SCOPE_READ);
        other_scope.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));
        other_scope.Attribute(FILESYSTEM_SCOPE_VOLUME, uint64_t{OTHER});

        const minstd::array<uint32_t, 1> boot_root = {ROOT};
        const minstd::array<uint32_t, 2> boot_data = {ROOT, DATA};
        const minstd::array<uint32_t, 1> other_root = {OTHER_ROOT};
        const minstd::array<uint32_t, 2> other_data = {OTHER_ROOT, OTHER_DATA};

        {
            const TestClient client(boot_scope);

            CHECK_TRUE(client.Loaded());
            CHECK_FALSE(AllowedIn(client.Scopes(), OTHER, other_root, {.writes_ = false, .item_ = false, .open_files_ = 0}));
            CHECK_FALSE(AllowedIn(client.Scopes(), OTHER, other_data, {.writes_ = false, .item_ = true, .open_files_ = 1}));
            CHECK_FALSE(MayUseVolume(client.Scopes(), OTHER));
            CHECK_TRUE(MayUseVolume(client.Scopes(), BOOT));
            CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, boot_data, {.writes_ = false, .item_ = true, .open_files_ = 1}));
        }

        {
            const TestClient client(other_scope);

            CHECK_TRUE(client.Loaded());
            CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, boot_root, {.writes_ = false, .item_ = false, .open_files_ = 0}));
            CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, boot_data, {.writes_ = false, .item_ = true, .open_files_ = 1}));
            CHECK_TRUE(MayUseVolume(client.Scopes(), OTHER));
            CHECK_TRUE(AllowedIn(client.Scopes(), OTHER, other_data, {.writes_ = false, .item_ = true, .open_files_ = 1}));
        }
    }

    TEST(FileRightsTests, LinesAreNotMixedTogether)
    {
        RecordBuilder record;
        ChannelLine(record);
        record.Attribute(FILESYSTEM_SCOPE_READ);
        record.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));
        ChannelLine(record);
        record.Attribute(FILESYSTEM_SCOPE_WRITE);
        record.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data/other"));

        const TestClient client(record);

        const minstd::array<uint32_t, 2> data = {ROOT, DATA};
        const minstd::array<uint32_t, 3> other = {ROOT, DATA, OTHER_FOLDER};

        CHECK_TRUE(client.Loaded());
        CHECK_TRUE(MayUseVolume(client.Scopes(), BOOT));
        CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, data, {.writes_ = false, .item_ = false, .open_files_ = 0}));
        CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, data, {.writes_ = true, .item_ = true, .open_files_ = 1}));
        CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, other, {.writes_ = true, .item_ = true, .open_files_ = 1}));
        CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, other, {.writes_ = false, .item_ = false, .open_files_ = 0}));
    }

    TEST(FileRightsTests, SystemFoldersAndAllInThemNeedSystemFiles)
    {
        for (const FakePath &folder : SYSTEM_PATHS)
        {
            RecordBuilder without;
            ChannelLine(without);
            without.Attribute(FILESYSTEM_SCOPE_READ);
            without.Attribute(FILESYSTEM_SCOPE_PATH, folder.path_);

            RecordBuilder with;
            ChannelLine(with);
            with.Attribute(FILESYSTEM_SCOPE_READ);
            with.Attribute(FILESYSTEM_SCOPE_SYSTEM_FILES);
            with.Attribute(FILESYSTEM_SCOPE_PATH, folder.path_);

            const minstd::array<uint32_t, 2> entered = {ROOT, folder.cluster_};
            const minstd::array<uint32_t, 3> below = {ROOT, folder.cluster_, folder.child_};

            {
                const TestClient client(without);

                CHECK_TRUE(client.Loaded());
                CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, entered, {.writes_ = false, .item_ = false, .open_files_ = 0}));
                CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, entered, {.writes_ = false, .item_ = true, .open_files_ = 1}));
                CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, below, {.writes_ = false, .item_ = false, .open_files_ = 0}));
                CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, below, {.writes_ = false, .item_ = true, .open_files_ = 1}));
            }

            {
                const TestClient client(with);

                CHECK_TRUE(client.Loaded());
                CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, entered, {.writes_ = false, .item_ = false, .open_files_ = 0}));
                CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, entered, {.writes_ = false, .item_ = true, .open_files_ = 1}));
                CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, below, {.writes_ = false, .item_ = true, .open_files_ = 1}));
            }
        }
    }

    TEST(FileRightsTests, RootNeedsSystemFilesForWhatIsDirectlyInIt)
    {
        RecordBuilder without;
        ChannelLine(without);
        without.Attribute(FILESYSTEM_SCOPE_READ);
        without.Attribute(FILESYSTEM_SCOPE_WRITE);
        without.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/"));

        RecordBuilder with;
        ChannelLine(with);
        with.Attribute(FILESYSTEM_SCOPE_READ);
        with.Attribute(FILESYSTEM_SCOPE_WRITE);
        with.Attribute(FILESYSTEM_SCOPE_SYSTEM_FILES);
        with.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/"));

        const minstd::array<uint32_t, 1> root = {ROOT};
        const minstd::array<uint32_t, 2> services = {ROOT, SERVICES};
        const minstd::array<uint32_t, 2> data = {ROOT, DATA};

        {
            const TestClient client(without);

            CHECK_TRUE(client.Loaded());
            CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, root, {.writes_ = false, .item_ = false, .open_files_ = 0}));
            CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, root, {.writes_ = false, .item_ = true, .open_files_ = 1}));
            CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, root, {.writes_ = true, .item_ = true, .open_files_ = 1}));
            CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, services, {.writes_ = false, .item_ = false, .open_files_ = 0}));
            CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, services, {.writes_ = false, .item_ = true, .open_files_ = 1}));
            CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, data, {.writes_ = true, .item_ = true, .open_files_ = 1}));
        }

        {
            const TestClient client(with);

            CHECK_TRUE(client.Loaded());
            CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, root, {.writes_ = false, .item_ = true, .open_files_ = 1}));
            CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, root, {.writes_ = true, .item_ = true, .open_files_ = 1}));
            CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, services, {.writes_ = false, .item_ = false, .open_files_ = 0}));
            CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, services, {.writes_ = false, .item_ = true, .open_files_ = 1}));
        }
    }

    TEST(FileRightsTests, AScopesFolderThatIsNotThereAllowsNothing)
    {
        for (const minstd::string_view path : {minstd::string_view("/data/gone"), minstd::string_view("/data")})
        {
            RecordBuilder record;
            ChannelLine(record);
            record.Attribute(FILESYSTEM_SCOPE_WRITE);
            record.Attribute(FILESYSTEM_SCOPE_PATH, path);

            const TestClient client(record);
            const minstd::array<uint32_t, 2> data = {ROOT, DATA};

            CHECK_EQUAL(path == minstd::string_view("/data"), AllowedIn(client.Scopes(), BOOT, data, {}));
        }
    }

    TEST(FileRightsTests, AnotherVolumeHasNoSystemFiles)
    {
        RecordBuilder root;
        ChannelLine(root);
        root.Attribute(FILESYSTEM_SCOPE_READ);
        root.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/"));
        root.Attribute(FILESYSTEM_SCOPE_VOLUME, uint64_t{OTHER});

        RecordBuilder services;
        ChannelLine(services);
        services.Attribute(FILESYSTEM_SCOPE_READ);
        services.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/services"));
        services.Attribute(FILESYSTEM_SCOPE_VOLUME, uint64_t{OTHER});

        const minstd::array<uint32_t, 1> boot_root = {ROOT};
        const minstd::array<uint32_t, 1> other_root = {OTHER_ROOT};
        const minstd::array<uint32_t, 2> other_services = {OTHER_ROOT, OTHER_SERVICES};

        {
            const TestClient client(root);

            CHECK_TRUE(client.Loaded());
            CHECK_TRUE(AllowedIn(client.Scopes(), OTHER, other_root, {.writes_ = false, .item_ = true, .open_files_ = 1}));
            CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, boot_root, {.writes_ = false, .item_ = true, .open_files_ = 1}));
        }

        {
            const TestClient client(services);

            CHECK_TRUE(client.Loaded());
            CHECK_TRUE(AllowedIn(client.Scopes(), OTHER, other_services, {.writes_ = false, .item_ = false, .open_files_ = 0}));
            CHECK_TRUE(AllowedIn(client.Scopes(), OTHER, other_services, {.writes_ = false, .item_ = true, .open_files_ = 1}));
        }
    }

    TEST(FileRightsTests, OpenFilesAllowsThatManyAndNoMore)
    {
        const uint64_t limits[] = {0, 1, 4};

        for (uint64_t limit : limits)
        {
            RecordBuilder record;
            ChannelLine(record);
            record.Attribute(FILESYSTEM_SCOPE_READ);
            record.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));
            record.Attribute(FILESYSTEM_SCOPE_OPEN_FILES, limit);

            RecordBuilder without;
            ChannelLine(without);
            without.Attribute(FILESYSTEM_SCOPE_READ);
            without.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));

            const TestClient client(record);
            const TestClient unlimited(without);

            const minstd::array<uint32_t, 2> data = {ROOT, DATA};

            CHECK_TRUE(client.Loaded());
            CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, data, {.writes_ = false, .item_ = false, .open_files_ = 0}));
            CHECK_TRUE(AllowedIn(client.Scopes(), BOOT, data, {.writes_ = false, .item_ = true, .open_files_ = static_cast<uint32_t>(limit)}));
            CHECK_FALSE(AllowedIn(client.Scopes(), BOOT, data, {.writes_ = false, .item_ = true, .open_files_ = static_cast<uint32_t>(limit) + 1}));

            CHECK_TRUE(unlimited.Loaded());
            CHECK_TRUE(AllowedIn(unlimited.Scopes(), BOOT, data, {.writes_ = false, .item_ = true, .open_files_ = 1000}));
        }
    }

    TEST(FileRightsTests, KernelMayAskForAnything)
    {
        FakeClientGrants grants;

        grants.KernelCalls(true);

        ClientScopes scopes;

        CHECK_TRUE(scopes.Load<FileRights>(0, CHANNEL_KERNEL_CLIENT));
        CHECK_TRUE(scopes.Unlimited());
        CHECK_TRUE(MayUseVolume(scopes, OTHER));
        CHECK_TRUE(MayUseVolume(scopes, FARTHER));

        FolderCheck check(scopes, OTHER, [](minstd::string_view) { return minstd::optional<uint32_t>{}; });

        check.Enter(OTHER_ROOT);
        check.Enter(OTHER_DATA);

        CHECK_TRUE(check.Allows({.writes_ = false, .item_ = false, .open_files_ = 0}));
        CHECK_TRUE(check.Allows({.writes_ = true, .item_ = true, .open_files_ = 1000}));
    }

    TEST(FileRightsTests, MayUseVolumeFollowsTheLinesPaths)
    {
        RecordBuilder record;
        ChannelLine(record);
        record.Attribute(FILESYSTEM_SCOPE_READ);
        record.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data"));
        ChannelLine(record);
        record.Attribute(FILESYSTEM_SCOPE_READ);
        record.Attribute(FILESYSTEM_SCOPE_PATH, minstd::string_view("/data/logs"));
        record.Attribute(FILESYSTEM_SCOPE_VOLUME, uint64_t{FARTHER});

        RecordBuilder without_path;
        ChannelLine(without_path);
        without_path.Attribute(FILESYSTEM_SCOPE_READ);

        const TestClient client(record);

        CHECK_TRUE(client.Loaded());
        CHECK_TRUE(MayUseVolume(client.Scopes(), BOOT));
        CHECK_TRUE(MayUseVolume(client.Scopes(), FARTHER));
        CHECK_FALSE(MayUseVolume(client.Scopes(), OTHER));

        {
            const TestClient none(without_path);

            CHECK_TRUE(none.Loaded());
            CHECK_FALSE(MayUseVolume(none.Scopes(), BOOT));
        }
    }

    TEST(FileRightsTests, UnderstandsExactlyTheNamesFilesystemUnderstands)
    {
        ForEachWord(minstd::string_view(FILESYSTEM_UNDERSTANDS), [](minstd::string_view name)
                    {
                        RecordBuilder good;
                        ChannelLine(good);
                        AddAttribute(good, name, ValueTypeOf(name));

                        RecordBuilder wrong_type;
                        ChannelLine(wrong_type);
                        AddAttribute(wrong_type, name, SomeOtherType(ValueTypeOf(name)));

                        RecordBuilder unknown;
                        ChannelLine(unknown);
                        AddAttribute(unknown, minstd::string_view("reading"), ValueTypeOf(name));

                        CHECK_TRUE(Loads(good));
                        CHECK_FALSE(Loads(wrong_type));
                        CHECK_FALSE(Loads(unknown));
                    });
    }
} // namespace
