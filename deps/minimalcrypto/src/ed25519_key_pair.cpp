// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "ed25519_key_pair.h"

#include "curve25519_point.h"
#include "scalar25519.h"
#include "sha2.h"
#include "wiped.h"

namespace minimalcrypto
{
    namespace
    {
        using detail::BASE_POINT;
        using detail::curve_point;
        using detail::public_scalar;
        using detail::secret_scalar;
        using detail::wiped;

        using encoded_point = minstd::array<uint8_t, 32>;

        struct multiplication
        {
            curve_point sum_;
            curve_point with_base_;
        };

        //  Adds the base point at every bit, and keeps the result only where the bit is set.

        [[gnu::noinline]] encoded_point multiply_base(const secret_scalar &scalar) noexcept
        {
            wiped<multiplication> working;
            curve_point &sum = working->sum_;
            curve_point &with_base = working->with_base_;

            sum.set_neutral();

            for (size_t bit = secret_scalar::BITS; bit-- > 0;)
            {
                sum.double_in_place();
                with_base = sum;
                with_base += BASE_POINT;
                sum.replace_if(scalar.bit_mask(bit), with_base);
            }

            const encoded_point point = sum.encode();
            declassify(point);

            return point;
        }
    } // namespace

    //  The seed's hash: the key's scalar, with the bits set and cleared that RFC 8032 asks for, then the prefix that makes
    //      each message's nonce.

    struct ed25519_key_pair::halves
    {
        explicit halves(const ed25519_seed &seed) noexcept
        {
            const sha512::secret_digest_type digest = sha512().update(seed.expose()).finish_secret();

            byte_region(scalar_.value_).put(digest.expose().first(32));
            byte_region(prefix_.value_).put(digest.expose().subview(32));

            scalar_->operator[](0) &= 0xF8;
            scalar_->operator[](31) = static_cast<uint8_t>((scalar_->operator[](31) & 0x7F) | 0x40);
        }

        wiped<minstd::array<uint8_t, 32>> scalar_;
        wiped<minstd::array<uint8_t, 32>> prefix_;
    };

    ed25519_key_pair::ed25519_key_pair(const halves &expanded) noexcept
        : scalar_(expanded.scalar_.value_),
          prefix_(expanded.prefix_.value_),
          public_key_(multiply_base(secret_scalar(byte_view(expanded.scalar_.value_))))
    {
    }

    ed25519_key_pair ed25519_key_pair::from_seed(const ed25519_seed &seed) noexcept
    {
        return ed25519_key_pair(halves(seed));
    }

    ed25519_key_pair::sign_result ed25519_key_pair::sign(byte_view message) const noexcept
    {
        const secret_scalar nonce(sha512().update(prefix_.expose()).update(message).finish_secret());
        const encoded_point point = multiply_base(nonce);

        const public_scalar challenge(sha512().update(point).update(public_key_).update(message).finish());

        ed25519_signature::array_type bytes;
        byte_region(bytes).put(point);
        byte_region(bytes).subregion(32).put(nonce.plus_product(challenge, secret_scalar(scalar_.expose())));

        declassify(bytes);

        const ed25519_signature signature(bytes);

        if (!verify(public_key_, message, signature))
        {
            return minstd::unexpected(ed25519_sign_result_code::FAULT);
        }

        return sign_result(minstd::in_place, bytes);
    }
} // namespace minimalcrypto
