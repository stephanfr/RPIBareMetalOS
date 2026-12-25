// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cli/test_command.h"

#include <chrono>
#include <format>

#include <ed25519.h>
#include <sha2.h>

#include "asm_globals.h"
#include "devices/physical_timer.h"

namespace cli::commands
{
    namespace signature_test
    {
        using minimalcrypto::byte_view;
        using minimalcrypto::ed25519_public_key;
        using minimalcrypto::ed25519_signature;
        using minimalcrypto::sha512;

        //  RFC 8032, section 7.1, "TEST SHA(abc)": the message is the SHA-512 of "abc".

        constexpr uint8_t PUBLIC_KEY[ed25519_public_key::SIZE] =
            {0xec, 0x17, 0x2b, 0x93, 0xad, 0x5e, 0x56, 0x3b, 0xf4, 0x93, 0x2c, 0x70, 0xe1, 0x24, 0x50, 0x34,
             0xc3, 0x54, 0x67, 0xef, 0x2e, 0xfd, 0x4d, 0x64, 0xeb, 0xf8, 0x19, 0x68, 0x34, 0x67, 0xe2, 0xbf};

        constexpr uint8_t SIGNATURE[ed25519_signature::SIZE] =
            {0xdc, 0x2a, 0x44, 0x59, 0xe7, 0x36, 0x96, 0x33, 0xa5, 0x2b, 0x1b, 0xf2, 0x77, 0x83, 0x9a, 0x00,
             0x20, 0x10, 0x09, 0xa3, 0xef, 0xbf, 0x3e, 0xcb, 0x69, 0xbe, 0xa2, 0x18, 0x6c, 0x26, 0xb5, 0x89,
             0x09, 0x35, 0x1f, 0xc9, 0xac, 0x90, 0xb3, 0xec, 0xfd, 0xfb, 0xc7, 0xc6, 0x64, 0x31, 0xe0, 0x30,
             0x3d, 0xca, 0x17, 0x9c, 0x13, 0x8a, 0xc1, 0x7a, 0xd9, 0xbe, 0xf1, 0x17, 0x73, 0x31, 0xa7, 0x04};

        constexpr uint32_t TIMED_VERIFIES = 20;
        constexpr size_t TIMED_HASH_BYTES = 0x100000;

        uint32_t CheckVerify(CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            constexpr uint8_t ABC[] = {'a', 'b', 'c'};
            const ed25519_public_key public_key(PUBLIC_KEY);
            const ed25519_signature signature(SIGNATURE);
            const sha512::digest_type message = sha512().update(ABC).finish();

            uint32_t accepted = 0;
            const auto start = PhysicalTimer::Now();

            for (uint32_t i = 0; i < TIMED_VERIFIES; i++)
            {
                accepted += minimalcrypto::verify(public_key, message, signature) ? 1 : 0;
            }

            const int64_t each_us = minstd::chrono::duration_cast<minstd::chrono::microseconds>(PhysicalTimer::Now() - start).count() / TIMED_VERIFIES;

            const bool forged = minimalcrypto::verify(public_key, sha512().update(byte_view(ABC).first(2)).finish(), signature);

            context << minstd::format(buffer, "  Ed25519: {} of {} valid signatures accepted, {} us each; a changed message {}\n", accepted, TIMED_VERIFIES,
                                      each_us, forged ? "ACCEPTED" : "refused");

            return ((accepted != TIMED_VERIFIES) || forged) ? 1 : 0;
        }

        //  The kernel's own first megabyte: memory that is there on every board.

        void ReportHashSpeed(CLISessionContext &context)
        {
            minstd::fixed_string<MAX_CLI_COMMAND_LENGTH> buffer;
            const auto start = PhysicalTimer::Now();

            (void)sha512().update(byte_view(reinterpret_cast<const uint8_t *>(&__start), TIMED_HASH_BYTES)).finish();

            const int64_t elapsed_us = minstd::chrono::duration_cast<minstd::chrono::microseconds>(PhysicalTimer::Now() - start).count();

            context << minstd::format(buffer, "  SHA-512: 1 MB in {} us\n", elapsed_us);
        }
    } // namespace signature_test

    const CLITestSignatureCommand CLITestSignatureCommand::instance;

    void CLITestSignatureCommand::ProcessToken(CommandParser &, CLISessionContext &context) const
    {
        context << "\ntest signature: the signature check that signed images rely on\n";

        const uint32_t failures = signature_test::CheckVerify(context);

        signature_test::ReportHashSpeed(context);

        context << ((failures == 0) ? "PASS: signature test\n" : "FAIL: signature test\n");
    }
} // namespace cli::commands
