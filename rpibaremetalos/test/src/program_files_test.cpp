// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"

#include "services/program_files.h"

#include "heaps.h"

namespace
{
    uint32_t files_alive = 0;

    class FakeFile
    {
    public:
        explicit FakeFile(uint8_t version)
            : content_{version, 7}
        {
            files_alive++;
        }

        ~FakeFile()
        {
            files_alive--;
        }

        minstd::byte_view bytes() const
        {
            return minstd::byte_view(content_, sizeof(content_));
        }

    private:
        uint8_t content_[2];
    };

    using ProgramFiles = BasicProgramFiles<FakeFile>;

    minstd::unique_ptr<FakeFile> Version(uint8_t version)
    {
        return dynamic_new<FakeFile>(version);
    }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(ProgramFilesTests)
    {
        void setup()
        {
            files_alive = 0;
        }
    };
#pragma GCC diagnostic pop

    TEST(ProgramFilesTests, KeepsTheFileADriverStartedFromUntilForgotten)
    {
        ProgramFiles files;

        CHECK_TRUE(files.Empty());
        CHECK_TRUE(files.Bytes().empty());

        files.Started(Version(1));
        CHECK_FALSE(files.Empty());
        CHECK_FALSE(files.OnTrial());
        CHECK_EQUAL(1, files.Bytes()[0]);

        for (uint32_t i = 0; i < 10; i++)
        {
            CHECK_FALSE(files.Exited());
        }

        CHECK_FALSE(files.RollBack());
        CHECK_EQUAL(1, files.Bytes()[0]);

        files.Forget();
        CHECK_TRUE(files.Empty());
        CHECK_EQUAL(0U, files_alive);
    }

    TEST(ProgramFilesTests, ANewVersionThatKeepsExitingIsReplacedByTheOld)
    {
        ProgramFiles files;

        files.Started(Version(1));
        files.Adopt(Version(2));
        CHECK_TRUE(files.OnTrial());
        CHECK_EQUAL(2, files.Bytes()[0]);

        CHECK_FALSE(files.Exited());
        CHECK_FALSE(files.Exited());
        CHECK_EQUAL(2, files.Bytes()[0]);
        CHECK_TRUE(files.Exited());
        CHECK_EQUAL(1, files.Bytes()[0]);
        CHECK_FALSE(files.OnTrial());
        CHECK_FALSE(files.Exited());
        CHECK_EQUAL(1U, files_alive);
    }

    TEST(ProgramFilesTests, AVersionPastItsTrialStays)
    {
        ProgramFiles files;

        files.Started(Version(1));
        files.Adopt(Version(2));
        CHECK_FALSE(files.Exited());
        files.EndTrial();
        CHECK_EQUAL(1U, files_alive);

        for (uint32_t i = 0; i < 10; i++)
        {
            CHECK_FALSE(files.Exited());
        }

        CHECK_FALSE(files.RollBack());
        CHECK_EQUAL(2, files.Bytes()[0]);
    }

    TEST(ProgramFilesTests, ASwapDuringATrialKeepsTheProvenVersion)
    {
        ProgramFiles files;

        files.Started(Version(1));
        files.Adopt(Version(2));
        CHECK_FALSE(files.Exited());
        files.Adopt(Version(3));
        CHECK_EQUAL(2U, files_alive);

        CHECK_FALSE(files.Exited());
        CHECK_FALSE(files.Exited());
        CHECK_TRUE(files.Exited());
        CHECK_EQUAL(1, files.Bytes()[0]);
    }

    TEST(ProgramFilesTests, TheSameBytesNeedNoTrial)
    {
        ProgramFiles files;

        files.Started(Version(1));
        files.Adopt(Version(1));
        CHECK_FALSE(files.OnTrial());
        CHECK_EQUAL(1U, files_alive);

        //  Back to the proven version by a swap ends a trial too.

        files.Adopt(Version(2));
        files.Adopt(Version(1));
        CHECK_FALSE(files.OnTrial());
        CHECK_EQUAL(1U, files_alive);

        //  With nothing to go back to there is no trial either.

        files.Forget();
        files.Adopt(Version(4));
        CHECK_FALSE(files.OnTrial());
        CHECK_EQUAL(4, files.Bytes()[0]);
    }
}
