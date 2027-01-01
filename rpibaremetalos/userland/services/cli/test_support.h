// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include <stdint.h>

#include <chrono>
#include <format>
#include <string_view>

#include "devices/physical_timer.h"
#include "events.h"
#include "program_control.h"
#include "session.h"

//  One run of a test: its output, and how many of its checks failed.
//
//      TestRun run(session);
//      if (run.Check(Connect(), "no connection")) { run << "  connected\n"; }
//      run.End("network service test");                                        //  "PASS: ..." or "FAIL: ...", which scripts look for

class TestRun
{
public:
    explicit TestRun(Session &session)
        : session_(session)
    {
    }

    TestRun &operator<<(minstd::string_view text)
    {
        session_ << text;
        return *this;
    }

    void Fail(minstd::string_view what)
    {
        session_ << "  FAIL: " << what << "\n";
        failures_++;
    }

    //  'ok', after saying what failed if it isn't.

    bool Check(bool ok, minstd::string_view what)
    {
        if (!ok)
        {
            Fail(what);
        }

        return ok;
    }

    uint32_t Failures() const
    {
        return failures_;
    }

    void End(minstd::string_view test)
    {
        line_buffer line;

        if (failures_ == 0)
        {
            session_ << minstd::format(line, "PASS: {}\n", test);
        }
        else
        {
            session_ << minstd::format(line, "FAIL: {} -- {} check(s) failed\n", test, failures_);
        }
    }

private:
    Session &session_;
    uint32_t failures_ = 0;
};

inline uint64_t NowUs()
{
    return static_cast<uint64_t>(minstd::chrono::duration_cast<minstd::chrono::microseconds>(PhysicalTimer::Now().time_since_epoch()).count());
}

inline void PauseFor(minstd::chrono::microseconds duration)
{
    Pause(static_cast<uint64_t>(duration.count()));
}

//  Whether 'done' came to hold before 'timeout' passed.

template <typename Done>
bool Await(Done &&done, minstd::chrono::milliseconds timeout = minstd::chrono::milliseconds(10000),
           minstd::chrono::milliseconds poll = minstd::chrono::milliseconds(10))
{
    const auto deadline = PhysicalTimer::Now() + timeout;

    while (PhysicalTimer::Now() < deadline)
    {
        if (done())
        {
            return true;
        }

        PauseFor(poll);
    }

    return done();
}

//  All zeros if there is no such program.

inline ProgramInformation ProgramNow(minstd::string_view name)
{
    return InspectProgram(name).value_or(ProgramInformation{});
}

//  The program manager gives a new process 30 s to load.

constexpr minstd::chrono::milliseconds SWAP_LIMIT(36000);

inline bool SwapEnded(const ProgramInformation &before, const ProgramInformation &now)
{
    return now.swaps_ + now.failed_swaps_ != before.swaps_ + before.failed_swaps_;
}

//  Whether the driver was swapped, once that has ended.  'meanwhile' is called over and over until then.

template <typename Meanwhile>
bool SwapAndWait(minstd::string_view name, Meanwhile &&meanwhile, bool drop_state = false)
{
    const ProgramInformation before = ProgramNow(name);
    const auto ended = [&]()
    {
        meanwhile();
        return SwapEnded(before, ProgramNow(name));
    };

    return RequestSwap(name, drop_state) && Await(ended, SWAP_LIMIT, minstd::chrono::milliseconds(1)) &&
           (ProgramNow(name).swaps_ == before.swaps_ + 1);
}

inline bool SwapAndWait(minstd::string_view name, bool drop_state = false)
{
    return SwapAndWait(name, []() {}, drop_state);
}
