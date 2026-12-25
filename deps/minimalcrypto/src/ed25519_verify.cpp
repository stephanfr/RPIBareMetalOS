// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "ed25519.h"

#include "curve25519_point.h"
#include "scalar25519.h"
#include "sha2.h"

namespace minimalcrypto
{
    namespace
    {
        using detail::BASE_POINT;
        using detail::curve_point;
        using detail::public_scalar;

        //  These two are out of line so that neither's working storage is on the stack with the other's: EL3 has 4 KB of it.

        [[gnu::noinline]] public_scalar challenge(const ed25519_public_key &key, byte_view message, byte_view encoded_point) noexcept
        {
            return public_scalar(sha512().update(encoded_point).update(key).update(message).finish());
        }

        //  s B + k P, both products in one pass over the bits.

        [[gnu::noinline]] minstd::array<uint8_t, 32> multiply_and_add(const public_scalar &s, const public_scalar &k, const curve_point &point) noexcept
        {
            curve_point both;
            curve_point sum;

            both = BASE_POINT;
            both += point;
            sum.set_neutral();

            for (size_t bit = public_scalar::BITS; bit-- > 0;)
            {
                sum.double_in_place();

                if (s.bit(bit))
                {
                    sum += k.bit(bit) ? both : BASE_POINT;
                }
                else if (k.bit(bit))
                {
                    sum += point;
                }
            }

            return sum.encode();
        }
    } // namespace

    bool verify(const ed25519_public_key &key, byte_view message, const ed25519_signature &signature) noexcept
    {
        const byte_view encoded_point = signature.view().first(32);
        const public_scalar s(signature.view().subview(32));

        curve_point minus_key;

        if (!s.is_reduced() || !minus_key.decode(key).has_value() || minus_key.has_small_order())
        {
            return false;
        }

        minus_key.negate();

        //  s B - k A must be the signature's R.

        const minstd::array<uint8_t, 32> expected = multiply_and_add(s, challenge(key, message, encoded_point), minus_key);

        for (size_t i = 0; i < expected.size(); i++)
        {
            if (expected[i] != encoded_point[i])
            {
                return false;
            }
        }

        return true;
    }
} // namespace minimalcrypto
