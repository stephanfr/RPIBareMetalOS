// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "ed25519.h"

#include "sha512.h"

__extension__ typedef unsigned __int128 uint128_t;

//  An element of the field mod p = 2^255 - 19: five 51-bit limbs, least significant first.  Limbs may run over 51 bits
//      between multiplications.  Multiply and Subtract take limbs below 2^54 and 2^53 - 76 and leave them just over 2^51
//      and below 2^54.

typedef struct FieldElement
{
    uint64_t limb[5];
} FieldElement;

#define LIMB_BITS 51
#define LIMB_MASK ((1ull << LIMB_BITS) - 1)

//  A point of -x^2 + y^2 = 1 + d x^2 y^2 in extended coordinates: x = X/Z, y = Y/Z, T = XY/Z.

typedef struct Point
{
    FieldElement x;
    FieldElement y;
    FieldElement z;
    FieldElement t;
} Point;

static const FieldElement ZERO = {{0, 0, 0, 0, 0}};
static const FieldElement ONE = {{1, 0, 0, 0, 0}};

static const FieldElement CURVE_D = {{0x34dca135978a3ull, 0x1a8283b156ebdull, 0x5e7a26001c029ull, 0x739c663a03cbbull, 0x52036cee2b6ffull}};
static const FieldElement CURVE_2D = {{0x69b9426b2f159ull, 0x35050762add7aull, 0x3cf44c0038052ull, 0x6738cc7407977ull, 0x2406d9dc56dffull}};
static const FieldElement SQRT_MINUS_ONE = {{0x61b274a0ea0b0ull, 0xd5a5fc8f189dull, 0x7ef5e9cbd0c60ull, 0x78595a6804c9eull, 0x2b8324804fc1dull}};

static const Point BASE_POINT = {
    {{0x62d608f25d51aull, 0x412a4b4f6592aull, 0x75b7171a4b31dull, 0x1ff60527118feull, 0x216936d3cd6e5ull}},
    {{0x6666666666658ull, 0x4ccccccccccccull, 0x1999999999999ull, 0x3333333333333ull, 0x6666666666666ull}},
    {{1, 0, 0, 0, 0}},
    {{0x68ab3a5b7dda3ull, 0xeea2a5eadbbull, 0x2af8df483c27eull, 0x332b375274732ull, 0x67875f0fd78b7ull}}};

//  The order of the base point: 2^252 + 27742317777372353535851937790883648493.

static const uint64_t GROUP_ORDER[4] = {0x5812631a5cf5d3edull, 0x14def9dea2f79cd6ull, 0, 0x1000000000000000ull};

#define SCALAR_BITS 253

static void Add(FieldElement *result, const FieldElement *a, const FieldElement *b)
{
    for (uint32_t i = 0; i < 5; i++)
    {
        result->limb[i] = a->limb[i] + b->limb[i];
    }
}

//  Adds 4p first, so no limb goes below zero.

static void Subtract(FieldElement *result, const FieldElement *a, const FieldElement *b)
{
    result->limb[0] = (a->limb[0] + 0x1FFFFFFFFFFFB4ull) - b->limb[0];

    for (uint32_t i = 1; i < 5; i++)
    {
        result->limb[i] = (a->limb[i] + 0x1FFFFFFFFFFFFCull) - b->limb[i];
    }
}

//  A product of limbs that passes 2^255 comes back in at the bottom, times 19.

static void Multiply(FieldElement *result, const FieldElement *a, const FieldElement *b)
{
    const uint64_t a0 = a->limb[0];
    const uint64_t a1 = a->limb[1];
    const uint64_t a2 = a->limb[2];
    const uint64_t a3 = a->limb[3];
    const uint64_t a4 = a->limb[4];

    const uint64_t b0 = b->limb[0];
    const uint64_t b1 = b->limb[1];
    const uint64_t b2 = b->limb[2];
    const uint64_t b3 = b->limb[3];
    const uint64_t b4 = b->limb[4];

    const uint64_t b1_19 = b1 * 19;
    const uint64_t b2_19 = b2 * 19;
    const uint64_t b3_19 = b3 * 19;
    const uint64_t b4_19 = b4 * 19;

    const uint128_t r0 = ((uint128_t)a0 * b0) + ((uint128_t)a1 * b4_19) + ((uint128_t)a2 * b3_19) + ((uint128_t)a3 * b2_19) + ((uint128_t)a4 * b1_19);
    uint128_t r1 = ((uint128_t)a0 * b1) + ((uint128_t)a1 * b0) + ((uint128_t)a2 * b4_19) + ((uint128_t)a3 * b3_19) + ((uint128_t)a4 * b2_19);
    uint128_t r2 = ((uint128_t)a0 * b2) + ((uint128_t)a1 * b1) + ((uint128_t)a2 * b0) + ((uint128_t)a3 * b4_19) + ((uint128_t)a4 * b3_19);
    uint128_t r3 = ((uint128_t)a0 * b3) + ((uint128_t)a1 * b2) + ((uint128_t)a2 * b1) + ((uint128_t)a3 * b0) + ((uint128_t)a4 * b4_19);
    uint128_t r4 = ((uint128_t)a0 * b4) + ((uint128_t)a1 * b3) + ((uint128_t)a2 * b2) + ((uint128_t)a3 * b1) + ((uint128_t)a4 * b0);

    r1 += (uint64_t)(r0 >> LIMB_BITS);
    r2 += (uint64_t)(r1 >> LIMB_BITS);
    r3 += (uint64_t)(r2 >> LIMB_BITS);
    r4 += (uint64_t)(r3 >> LIMB_BITS);

    const uint64_t low = ((uint64_t)r0 & LIMB_MASK) + ((uint64_t)(r4 >> LIMB_BITS) * 19);

    result->limb[0] = low & LIMB_MASK;
    result->limb[1] = ((uint64_t)r1 & LIMB_MASK) + (low >> LIMB_BITS);
    result->limb[2] = (uint64_t)r2 & LIMB_MASK;
    result->limb[3] = (uint64_t)r3 & LIMB_MASK;
    result->limb[4] = (uint64_t)r4 & LIMB_MASK;
}

static void Square(FieldElement *result, const FieldElement *a)
{
    Multiply(result, a, a);
}

//  a^((p - 5) / 8) = a^(2^252 - 3): every exponent bit is set but bit 1.

static void PowerForRoot(FieldElement *result, const FieldElement *a)
{
    FieldElement power = *a;

    for (int32_t bit = 250; bit >= 0; bit--)
    {
        Square(&power, &power);

        if (bit != 1)
        {
            Multiply(&power, &power, a);
        }
    }

    *result = power;
}

//  a^(p - 2), as p - 2 = 8 * (2^252 - 3) + 3.

static void Invert(FieldElement *result, const FieldElement *a)
{
    FieldElement power;

    PowerForRoot(&power, a);
    Square(&power, &power);
    Square(&power, &power);
    Square(&power, &power);
    Multiply(&power, &power, a);
    Multiply(&power, &power, a);
    Multiply(result, &power, a);
}

static void FieldToBytes(uint8_t bytes[32], const FieldElement *a)
{
    uint64_t limb[5];
    uint64_t carry = 0;

    for (uint32_t i = 0; i < 5; i++)
    {
        limb[i] = a->limb[i];
    }

    for (uint32_t pass = 0; pass < 2; pass++)
    {
        for (uint32_t i = 0; i < 5; i++)
        {
            limb[i] += carry;
            carry = limb[i] >> LIMB_BITS;
            limb[i] &= LIMB_MASK;
        }

        carry *= 19;
    }

    limb[0] += carry;

    //  Now below 2^255 + 19, so at most one p too many: exactly when adding 19 carries out of bit 255.

    carry = 19;

    for (uint32_t i = 0; i < 5; i++)
    {
        carry = (limb[i] + carry) >> LIMB_BITS;
    }

    carry *= 19;

    for (uint32_t i = 0; i < 5; i++)
    {
        limb[i] += carry;
        carry = limb[i] >> LIMB_BITS;
        limb[i] &= LIMB_MASK;
    }

    const uint64_t words[4] = {limb[0] | (limb[1] << 51), (limb[1] >> 13) | (limb[2] << 38), (limb[2] >> 26) | (limb[3] << 25),
                               (limb[3] >> 39) | (limb[4] << 12)};

    for (uint32_t i = 0; i < 32; i++)
    {
        bytes[i] = (uint8_t)(words[i / 8] >> (8 * (i % 8)));
    }
}

static void WordsFromBytes(uint64_t words[4], const uint8_t bytes[32])
{
    for (uint32_t i = 0; i < 4; i++)
    {
        words[i] = 0;

        for (uint32_t j = 0; j < 8; j++)
        {
            words[i] |= (uint64_t)bytes[(8 * i) + j] << (8 * j);
        }
    }
}

//  Drops bit 255, the encoded point's sign.

static void FieldFromBytes(FieldElement *result, const uint8_t bytes[32])
{
    uint64_t words[4];

    WordsFromBytes(words, bytes);

    result->limb[0] = words[0] & LIMB_MASK;
    result->limb[1] = ((words[0] >> 51) | (words[1] << 13)) & LIMB_MASK;
    result->limb[2] = ((words[1] >> 38) | (words[2] << 26)) & LIMB_MASK;
    result->limb[3] = ((words[2] >> 25) | (words[3] << 39)) & LIMB_MASK;
    result->limb[4] = (words[3] >> 12) & LIMB_MASK;
}

static uint32_t BytesEqual(const uint8_t *a, const uint8_t *b, size_t size)
{
    for (size_t i = 0; i < size; i++)
    {
        if (a[i] != b[i])
        {
            return 0;
        }
    }

    return 1;
}

static uint32_t FieldEqual(const FieldElement *a, const FieldElement *b)
{
    uint8_t a_bytes[32];
    uint8_t b_bytes[32];

    FieldToBytes(a_bytes, a);
    FieldToBytes(b_bytes, b);

    return BytesEqual(a_bytes, b_bytes, 32);
}

static uint32_t IsOdd(const FieldElement *a)
{
    uint8_t bytes[32];

    FieldToBytes(bytes, a);

    return bytes[0] & 1;
}

//  Field by field: the compiler turns a whole point's copy into a call to memcpy, which EL2 and EL3 don't have.

static void SetPoint(Point *point, const FieldElement *x, const FieldElement *y, const FieldElement *z, const FieldElement *t)
{
    point->x = *x;
    point->y = *y;
    point->z = *z;
    point->t = *t;
}

//  Complete: correct for any two points of the curve, equal or not.

static void AddPoints(Point *result, const Point *p, const Point *q)
{
    FieldElement a;
    FieldElement b;
    FieldElement c;
    FieldElement d;
    FieldElement e;
    FieldElement f;
    FieldElement g;

    Subtract(&a, &p->y, &p->x);
    Subtract(&b, &q->y, &q->x);
    Multiply(&a, &a, &b);
    Add(&b, &p->y, &p->x);
    Add(&c, &q->y, &q->x);
    Multiply(&b, &b, &c);
    Multiply(&c, &p->t, &q->t);
    Multiply(&c, &c, &CURVE_2D);
    Multiply(&d, &p->z, &q->z);
    Add(&d, &d, &d);

    Subtract(&e, &b, &a);
    Subtract(&f, &d, &c);
    Add(&g, &d, &c);
    Add(&b, &b, &a);

    Multiply(&result->x, &e, &f);
    Multiply(&result->y, &g, &b);
    Multiply(&result->t, &e, &b);
    Multiply(&result->z, &f, &g);
}

static void DoublePoint(Point *point)
{
    FieldElement a;
    FieldElement b;
    FieldElement c;
    FieldElement e;
    FieldElement g;
    FieldElement h;

    Square(&a, &point->x);
    Square(&b, &point->y);
    Square(&c, &point->z);
    Add(&c, &c, &c);
    Add(&h, &a, &b);
    Add(&e, &point->x, &point->y);
    Square(&e, &e);
    Subtract(&e, &h, &e);
    Subtract(&g, &a, &b);
    Add(&c, &c, &g);

    Multiply(&point->x, &e, &c);
    Multiply(&point->y, &g, &h);
    Multiply(&point->t, &e, &h);
    Multiply(&point->z, &c, &g);
}

//  0 when the bytes aren't the canonical encoding of a point on the curve.

static uint32_t PointFromBytes(Point *point, const uint8_t bytes[32])
{
    const uint32_t sign = bytes[31] >> 7;

    FieldElement u;
    FieldElement v;
    FieldElement check;
    FieldElement x;
    uint8_t canonical[32];

    FieldFromBytes(&point->y, bytes);
    FieldToBytes(canonical, &point->y);
    canonical[31] |= (uint8_t)(sign << 7);

    if (!BytesEqual(canonical, bytes, 32))
    {
        return 0;
    }

    //  x^2 = u / v, with u = y^2 - 1 and v = d y^2 + 1.  The candidate root is u v^3 (u v^7)^((p - 5) / 8).

    Square(&u, &point->y);
    Multiply(&v, &u, &CURVE_D);
    Subtract(&u, &u, &ONE);
    Add(&v, &v, &ONE);

    Square(&check, &v);
    Multiply(&check, &check, &v); //  v^3
    Multiply(&x, &check, &u);     //  u v^3
    Square(&check, &check);
    Multiply(&check, &check, &v); //  v^7
    Multiply(&check, &check, &u); //  u v^7
    PowerForRoot(&check, &check);
    Multiply(&x, &x, &check);

    //  v x^2 is now u, or -u when the root is out by sqrt(-1), or neither when there is none.

    Square(&check, &x);
    Multiply(&check, &check, &v);

    if (!FieldEqual(&check, &u))
    {
        Add(&check, &check, &u);

        if (!FieldEqual(&check, &ZERO))
        {
            return 0;
        }

        Multiply(&x, &x, &SQRT_MINUS_ONE);
    }

    if (IsOdd(&x) != sign)
    {
        if (FieldEqual(&x, &ZERO))
        {
            return 0;
        }

        Subtract(&x, &ZERO, &x);
    }

    point->x = x;
    point->z = ONE;
    Multiply(&point->t, &point->x, &point->y);

    return 1;
}

static void PointToBytes(uint8_t bytes[32], const Point *point)
{
    FieldElement inverse;
    FieldElement x;
    FieldElement y;

    Invert(&inverse, &point->z);
    Multiply(&x, &point->x, &inverse);
    Multiply(&y, &point->y, &inverse);

    FieldToBytes(bytes, &y);
    bytes[31] |= (uint8_t)(IsOdd(&x) << 7);
}

//  Eight times such a point is the neutral one, whose x is 0.

static uint32_t HasSmallOrder(const Point *point)
{
    Point multiple;

    SetPoint(&multiple, &point->x, &point->y, &point->z, &point->t);
    DoublePoint(&multiple);
    DoublePoint(&multiple);
    DoublePoint(&multiple);

    return FieldEqual(&multiple.x, &ZERO);
}

static uint32_t BelowGroupOrder(const uint64_t scalar[4])
{
    for (int32_t i = 3; i >= 0; i--)
    {
        if (scalar[i] != GROUP_ORDER[i])
        {
            return scalar[i] < GROUP_ORDER[i];
        }
    }

    return 0;
}

//  The 512-bit little-endian digest mod the group order, by binary long division.

static void ReduceDigest(uint64_t scalar[4], const uint8_t digest[SHA512_DIGEST_SIZE])
{
    scalar[0] = 0;
    scalar[1] = 0;
    scalar[2] = 0;
    scalar[3] = 0;

    for (int32_t bit = 511; bit >= 0; bit--)
    {
        scalar[3] = (scalar[3] << 1) | (scalar[2] >> 63);
        scalar[2] = (scalar[2] << 1) | (scalar[1] >> 63);
        scalar[1] = (scalar[1] << 1) | (scalar[0] >> 63);
        scalar[0] = (scalar[0] << 1) | ((digest[bit / 8] >> (bit % 8)) & 1);

        if (!BelowGroupOrder(scalar))
        {
            uint64_t borrow = 0;

            for (uint32_t i = 0; i < 4; i++)
            {
                const uint128_t difference = ((uint128_t)scalar[i] - GROUP_ORDER[i]) - borrow;

                scalar[i] = (uint64_t)difference;
                borrow = (uint64_t)(difference >> 64) & 1;
            }
        }
    }
}

static uint32_t ScalarBit(const uint64_t scalar[4], uint32_t bit)
{
    return (uint32_t)(scalar[bit / 64] >> (bit % 64)) & 1;
}

uint32_t Ed25519Verify(const uint8_t signature[ED25519_SIGNATURE_SIZE], const uint8_t public_key[ED25519_PUBLIC_KEY_SIZE],
                       const uint8_t *message, size_t size)
{
    uint64_t s[4];
    uint64_t k[4];
    Point minus_key;

    WordsFromBytes(s, signature + 32);

    if (!BelowGroupOrder(s) || !PointFromBytes(&minus_key, public_key) || HasSmallOrder(&minus_key))
    {
        return 0;
    }

    Subtract(&minus_key.x, &ZERO, &minus_key.x);
    Subtract(&minus_key.t, &ZERO, &minus_key.t);

    //  A multiplication by 1 brings the limbs back down for the additions ahead.

    Multiply(&minus_key.x, &minus_key.x, &ONE);
    Multiply(&minus_key.t, &minus_key.t, &ONE);

    {
        Sha512 hash;
        uint8_t digest[SHA512_DIGEST_SIZE];

        Sha512Init(&hash);
        Sha512Update(&hash, signature, 32);
        Sha512Update(&hash, public_key, ED25519_PUBLIC_KEY_SIZE);
        Sha512Update(&hash, message, size);
        Sha512Final(&hash, digest);
        ReduceDigest(k, digest);
    }

    //  s B - k A, both products in one pass over the bits, must be the signature's R.

    Point both;
    Point sum;

    SetPoint(&sum, &ZERO, &ONE, &ONE, &ZERO);
    AddPoints(&both, &BASE_POINT, &minus_key);

    for (int32_t bit = SCALAR_BITS - 1; bit >= 0; bit--)
    {
        const uint32_t base = ScalarBit(s, (uint32_t)bit);
        const uint32_t key = ScalarBit(k, (uint32_t)bit);

        DoublePoint(&sum);

        if (base || key)
        {
            AddPoints(&sum, &sum, (base && key) ? &both : (base ? &BASE_POINT : &minus_key));
        }
    }

    uint8_t encoded[32];

    PointToBytes(encoded, &sum);

    return BytesEqual(encoded, signature, 32);
}
