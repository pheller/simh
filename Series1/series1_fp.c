/* series1_fp.c: IBM Series/1 floating-point arithmetic

   Copyright (c) 2026, Phillip Heller

   Permission is hereby granted, free of charge, to any person obtaining a
   copy of this software and associated documentation files (the "Software"),
   to deal in the Software without restriction, including without limitation
   the rights to use, copy, modify, merge, publish, distribute, sublicense,
   and/or sell copies of the Software, and to permit persons to whom the
   Software is furnished to do so, subject to the following conditions:

   The above copyright notice and this permission notice shall be included in
   all copies or substantial portions of the Software.

   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.

   IBM Series/1 Principles of Operation: GA34-0152-0
   IBM 4956 Model K00 Description: GA34-0851-0

   Hexadecimal floating point as described in GA34-0152 chapter 7.  A number is
   a sign, a characteristic (the exponent of 16, plus 64) and a fraction of 6
   (single) or 14 (double) hexadecimal digits.

   Every value here is 64 bits, as in a floating-point register.  A single
   precision operand uses only the high-order 32 bits.  A single precision
   result has 0 in the low-order 32 bits, except for a product, which has 14
   digits (p.7-9).

   Each function returns the exception conditions, 0 if there are none.
*/

#include "series1_defs.h"

#define FP_SIGN         (((t_uint64) 1) << 63)
#define FP_FRAC         ((((t_uint64) 1) << 56) - 1)    /* 14 digits */
#define FP_CHAR(x)      ((int32) (((x) >> 56) & 0x7F))
#define FP_BITS(dbl)    ((dbl) ? 56 : 24)               /* length of a fraction */

/* Assemble a result.  frac is right-aligned and bits long.  A characteristic
   out of range is an overflow (all ones) or an underflow (true zero), and a
   zero fraction is a true zero - GA34-0152 pp.7-2, 7-4, 7-5 */

static uint32 fp_pack(t_uint64 sign, int32 ch, t_uint64 frac, uint32 bits, t_uint64 *res)
{
*res = 0;
if (frac == 0)
    return 0;
if (ch < 0)
    return FPX_UNDERFLOW;
if (ch > 127) {
    *res = sign | (((t_uint64) 127) << 56) | ((FP_FRAC >> (56 - bits)) << (56 - bits));
    return FPX_OVERFLOW;
    }
*res = sign | (((t_uint64) ch) << 56) | (frac << (56 - bits));
return 0;
}

/* res = a + b - pp.7-8 to 7-10.  One guard digit takes part. */

uint32 fp_add(t_uint64 a, t_uint64 b, int dbl, t_uint64 *res)
{
uint32 bits = FP_BITS(dbl);
int32 ca = FP_CHAR(a), cb = FP_CHAR(b), ch, diff;
t_uint64 sa = a & FP_SIGN, sb = b & FP_SIGN, sign;
t_uint64 fa = ((a & FP_FRAC) >> (56 - bits)) << 4;      /* with guard digit */
t_uint64 fb = ((b & FP_FRAC) >> (56 - bits)) << 4;
t_uint64 sum;

ch = (ca > cb) ? ca : cb;
diff = ch - ca;                                         /* align the smaller one */
fa = (diff < 16) ? fa >> (4 * diff) : 0;
diff = ch - cb;
fb = (diff < 16) ? fb >> (4 * diff) : 0;

if (sa == sb) {                                         /* true addition: not normalized */
    sign = sa;
    sum = fa + fb;
    if (sum >> (bits + 4)) {                            /* carry */
        sum = sum >> 4;
        ch++;
        }
    }
else {                                                  /* true subtraction: normalized */
    sign = (fa >= fb) ? sa : sb;
    sum = (fa >= fb) ? fa - fb : fb - fa;
    while (sum && !(sum >> bits)) {                     /* high-order digit is 0 */
        sum = sum << 4;
        ch--;
        }
    }
return fp_pack(sign, ch, sum >> 4, bits, res);
}

/* res = a * b - pp.7-9, 7-10.  The product has 14 digits in either precision. */

uint32 fp_mul(t_uint64 a, t_uint64 b, int dbl, t_uint64 *res)
{
const t_uint64 m28 = (1 << 28) - 1;
uint32 drop = 56 - FP_BITS(dbl);
t_uint64 fa = ((a & FP_FRAC) >> drop) << drop;
t_uint64 fb = ((b & FP_FRAC) >> drop) << drop;
int32 ch = FP_CHAR(a) + FP_CHAR(b) - 64;
t_uint64 mid, lo, hi;

/* 112-bit product in hi and lo, 56 bits each */
mid = (fa >> 28) * (fb & m28) + (fa & m28) * (fb >> 28);
lo = (fa & m28) * (fb & m28) + ((mid & m28) << 28);
hi = (fa >> 28) * (fb >> 28) + (mid >> 28) + (lo >> 56);
lo = lo & FP_FRAC;
while ((hi | lo) && !(hi >> 52)) {                      /* normalize */
    hi = (hi << 4) | (lo >> 52);
    lo = (lo << 4) & FP_FRAC;
    ch--;
    }
return fp_pack((a ^ b) & FP_SIGN, ch, hi, 56, res);
}

/* res = a / b - pp.7-9, 7-10.  No remainder, and no normalization. */

uint32 fp_div(t_uint64 a, t_uint64 b, int dbl, t_uint64 *res)
{
uint32 bits = FP_BITS(dbl);
t_uint64 fa = (a & FP_FRAC) >> (56 - bits);
t_uint64 fb = (b & FP_FRAC) >> (56 - bits);
int32 ch = FP_CHAR(a) - FP_CHAR(b) + 64;
int32 i, n = (int32) bits;
t_uint64 quo, rem;

if (fb == 0) {
    *res = a;                                           /* dividend is not changed */
    return FPX_DIVIDE;
    }
quo = fa / fb;                                          /* integer part */
rem = fa % fb;
while (quo >> (bits - n)) {                             /* make the quotient a fraction */
    n = n - 4;
    ch++;
    }
for (i = 0; i < n; i++) {                               /* n more quotient bits */
    rem = rem << 1;
    quo = quo << 1;
    if (rem >= fb) {
        rem = rem - fb;
        quo = quo | 1;
        }
    }
return fp_pack((a ^ b) & FP_SIGN, ch, quo, bits, res);
}

/* Convert a signed integer - pp.8-68, 8-70 */

t_uint64 fp_from_int(int32 val)
{
t_uint64 res, frac = (val < 0) ? (t_uint64) -((t_int64) val) : (t_uint64) val;
int32 ch = 64 + 14;

while (frac && !(frac >> 52)) {
    frac = frac << 4;
    ch--;
    }
fp_pack((val < 0) ? FP_SIGN : 0, ch, frac, 56, &res);
return res;
}

/* Convert to a signed integer of the given length, dropping any fraction -
   pp.8-69, 8-71.  The manual does not say what is stored on an overflow; this
   gives the low-order bits. */

uint32 fp_to_int(t_uint64 a, int dbl, uint32 bits, uint32 *res)
{
uint32 drop = 56 - FP_BITS(dbl);
t_uint64 mag = ((a & FP_FRAC) >> drop) << drop;
t_uint64 max = (((t_uint64) 1) << (bits - 1)) - ((a & FP_SIGN) ? 0 : 1);
int32 digits = FP_CHAR(a) - 64;                         /* digits left of the point */
uint32 ovf = 0;

if (digits <= 0)
    mag = 0;
else if (digits <= 14)
    mag = mag >> (4 * (14 - digits));
else {
    for ( ; mag && (digits > 14); digits--) {           /* only if unnormalized can this fit */
        if (mag >> 60)
            ovf = 1;
        mag = mag << 4;
        }
    }
if (mag > max)
    ovf = 1;
if (a & FP_SIGN)
    mag = ~mag + 1;
*res = (uint32) (mag & ((((t_uint64) 1) << bits) - 1));
return ovf ? FPX_OVERFLOW : 0;
}
