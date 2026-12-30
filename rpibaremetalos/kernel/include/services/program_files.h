// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include <bytes>
#include <memory>

//  The files, kept in memory, that a program is restarted from.  One that a swap brought in is on trial while its bytes differ
//      from its predecessor's, which is kept meanwhile: Exited() puts that back once the new one has exited too often.
//
//  A process may be loading from Bytes(), so a file is dropped only once no process that started from it can be: the
//      program manager calls Adopt() with the old program loaded long since, and Exited() and Forget() with it released.
//
//  File needs only bytes().  Not thread safe.

template <typename File>
class BasicProgramFiles
{
public:
    using FilePointer = minstd::unique_ptr<File>;

    static constexpr uint32_t MAX_TRIAL_EXITS = 3;

    bool Empty() const
    {
        return !current_;
    }

    //  Empty if there is no file.

    minstd::byte_view Bytes() const
    {
        return current_ ? current_->bytes() : minstd::byte_view();
    }

    bool OnTrial() const
    {
        return static_cast<bool>(proven_);
    }

    //  The program started from 'file', in no swap.

    void Started(FilePointer file)
    {
        current_ = minstd::move(file);
        EndTrial();
    }

    //  A swap's new program has taken over.  A trial it cuts short leaves the file that was proven before it.

    void Adopt(FilePointer file)
    {
        if (!OnTrial())
        {
            proven_ = minstd::move(current_);
        }

        current_ = minstd::move(file);
        trial_exits_ = 0;

        if (proven_ && minstd::equal_bytes(proven_->bytes(), current_->bytes()))
        {
            EndTrial();
        }
    }

    void EndTrial()
    {
        proven_ = FilePointer();
        trial_exits_ = 0;
    }

    //  True if that put the proven file back.

    bool Exited()
    {
        return OnTrial() && (++trial_exits_ >= MAX_TRIAL_EXITS) && RollBack();
    }

    bool RollBack()
    {
        if (!OnTrial())
        {
            return false;
        }

        current_ = minstd::move(proven_);
        EndTrial();

        return true;
    }

    void Forget()
    {
        current_ = FilePointer();
        EndTrial();
    }

private:
    FilePointer current_;
    FilePointer proven_;            //  only during a trial
    uint32_t trial_exits_ = 0;
};
