#pragma once
#ifndef DIAMONDDOGS_MATH_POLYNOMIALS_HPP
#define DIAMONDDOGS_MATH_POLYNOMIALS_HPP
#include <cstdint>
#include <numbers>

// Coefficients shared by the scalar and SIMD transcendentals, in one place so they cannot drift. A
// coefficient differing between the two gives two plausible answers off in the fifth decimal, which
// only the accuracy sweeps in tests/unit_tests/MathTests.cpp would catch.
//
// Two kinds here. Derived series (powers of ln2 over factorials, odd reciprocals from atanh) are
// re-derivable from their own comment. The minimax tables are DirectXMath's (MIT, Microsoft;
// g_XMSinCoefficients0/1 and g_XMCosCoefficients0/1) and are *not* Taylor values - they are perturbed
// to flatten worst-case error, which buys the same accuracy two degrees lower. Their resemblance to
// 1/6 and 1/120 is why an edit here is easy to make and hard to notice.
namespace math::detail
{

// 2^f on [-0.5, 0.5]: 2^f = e^(f ln2), so term n is ln2^n / n!. Six terms leaves
// (ln2^7 / 7!) * 0.5^7 ~= 1.2e-7, under one float ulp - a minimax fit would save an op, not accuracy.
constexpr float k_Exp2Poly1 = 0.693147181f;    // ln2
constexpr float k_Exp2Poly2 = 0.240226507f;    // ln2^2 / 2
constexpr float k_Exp2Poly3 = 0.0555041087f;   // ln2^3 / 6
constexpr float k_Exp2Poly4 = 0.00961812911f;  // ln2^4 / 24
constexpr float k_Exp2Poly5 = 0.00133335581f;  // ln2^5 / 120
constexpr float k_Exp2Poly6 = 0.000154035304f; // ln2^6 / 720

// log2(m) via atanh: t = (m - 1) / (m + 1), log2(m) = (2 / ln2) * (t + t^3/3 + t^5/5 + ...).
// Folding the mantissa into [1/sqrt2, sqrt2) bounds |t| at ~0.1716, so terms through t^7 leave ~4e-8.
// Costs one divide to form t; a minimax polynomial in (m - 1) would drop it.
// todo-perf: fit that polynomial if Log2 ever shows up in a profile.
constexpr float k_Log2Scale = 2.88539008f;      // 2 / ln2
constexpr float k_Log2Poly1 = 1.0f;             // 1
constexpr float k_Log2Poly3 = 0.333333333f;     // 1/3
constexpr float k_Log2Poly5 = 0.2f;             // 1/5
constexpr float k_Log2Poly7 = 0.142857143f;     // 1/7

// sin / cos on [-pi/2, pi/2], DirectXMath minimax. sin is odd: x^3, x^5, x^7, x^9, x^11
constexpr float k_SinPoly3 = -0.166666667f;
constexpr float k_SinPoly5 = 0.00833333310f;
constexpr float k_SinPoly7 = -0.000198408744f;
constexpr float k_SinPoly9 = 2.7525562e-06f;
constexpr float k_SinPoly11 = -2.3889859e-08f;

// cos is even: x^2, x^4, x^6, x^8, x^10
constexpr float k_CosPoly2 = -0.5f;
constexpr float k_CosPoly4 = 0.041666638f;
constexpr float k_CosPoly6 = -0.0013888378f;
constexpr float k_CosPoly8 = 2.4760495e-05f;
constexpr float k_CosPoly10 = -2.6051615e-07f;

// Estimates: three terms, ~1e-5. Different *numbers* from the set above, not a truncation of it - a
// shorter minimax fit is refitted, which is why k_SinEstPoly3 is not k_SinPoly3
constexpr float k_SinEstPoly3 = -0.16665852f;
constexpr float k_SinEstPoly5 = 0.0083139502f;
constexpr float k_SinEstPoly7 = -0.00018524670f;

constexpr float k_CosEstPoly2 = -0.49992746f;
constexpr float k_CosEstPoly4 = 0.041493919f;
constexpr float k_CosEstPoly6 = -0.0012712436f;

// atan on [-1, 1], DirectXMath minimax (g_XMATanCoefficients0/1). Odd: x * (1 + x^2 * (...)).
// |x| > 1 reduces via atan(x) = pi/2 - atan(1/x), so this table covers the whole line
constexpr float k_ATanPoly3 = -0.3333314528f;
constexpr float k_ATanPoly5 = 0.1999355085f;
constexpr float k_ATanPoly7 = -0.1420889944f;
constexpr float k_ATanPoly9 = 0.1065626393f;
constexpr float k_ATanPoly11 = -0.0752896400f;
constexpr float k_ATanPoly13 = 0.0429096138f;
constexpr float k_ATanPoly15 = -0.0161657367f;
constexpr float k_ATanPoly17 = 0.0028662257f;

// Base conversions, so Exp/Log/Exp10/Log10 are all one multiply away from Exp2/Log2
constexpr float k_Log2OfE = 1.44269504f;
constexpr float k_LnOf2 = 0.693147181f;
constexpr float k_Log2Of10 = 3.32192809f;
constexpr float k_Log10Of2 = 0.301029996f;

// Reciprocal-sqrt seed: Lomont's refinement of the Quake constant. One Newton-Raphson step off this
// lands near 2e-3 relative, which is what ReciprocalSqrtEst promises on wasm. Improved constants and
// modified NR corrections: Walczyk, Moroz & Cieslinski, Entropy 23(1), 2021
constexpr uint32_t k_ReciprocalSqrtSeed = 0x5F375A86u;

// FDLIBM: Copyright (C) 1993 by Sun Microsystems, Inc. All rights reserved. Developed at SunPro, a Sun
// Microsystems, Inc. business. Permission to use, copy, modify, and distribute this software is freely granted,
// provided that this notice is preserved.
// We changed: it runs in SIMD lanes, branches are selects, and atan2 has our own argument reduction.

// e_exp.c, and the ln2 split that e_log.c also uses
constexpr double k_FdlibmLn2Hi = 6.93147180369123816490e-01;  // 0x3FE62E42FEE00000
constexpr double k_FdlibmLn2Lo = 1.90821492927058770002e-10;  // 0x3DEA39EF35793C76
constexpr double k_FdlibmInvLn2 = 1.44269504088896338700e+00; // 0x3FF71547652B82FE
constexpr double k_FdlibmExpP1 = 1.66666666666666019037e-01;  // 0x3FC555555555553E
constexpr double k_FdlibmExpP2 = -2.77777777770155933842e-03; // 0xBF66C16C16BEBD93
constexpr double k_FdlibmExpP3 = 6.61375632143793436117e-05;  // 0x3F11566AAF25DE2C
constexpr double k_FdlibmExpP4 = -1.65339022054652515390e-06; // 0xBEBBBD41C5D26BF1
constexpr double k_FdlibmExpP5 = 4.13813679705723846039e-08;  // 0x3E66376972BEA4D0

// e_log.c
constexpr double k_FdlibmLogLg1 = 6.666666666666735130e-01; // 0x3FE5555555555593
constexpr double k_FdlibmLogLg2 = 3.999999999940941908e-01; // 0x3FD999999997FA04
constexpr double k_FdlibmLogLg3 = 2.857142874366239149e-01; // 0x3FD2492494229359
constexpr double k_FdlibmLogLg4 = 2.222219843214978396e-01; // 0x3FCC71C51D8E78AF
constexpr double k_FdlibmLogLg5 = 1.818357216161805012e-01; // 0x3FC7466496CB03DE
constexpr double k_FdlibmLogLg6 = 1.531383769920937332e-01; // 0x3FC39A09D078C69F
constexpr double k_FdlibmLogLg7 = 1.479819860511658591e-01; // 0x3FC2F112DF3E5244

// e_asin.c (e_acos.c uses the same table)
constexpr double k_FdlibmPio2Hi = 1.57079632679489655800e+00;  // 0x3FF921FB54442D18
constexpr double k_FdlibmPio2Lo = 6.12323399573676603587e-17;  // 0x3C91A62633145C07
constexpr double k_FdlibmPio4Hi = 7.85398163397448278999e-01;  // 0x3FE921FB54442D18
constexpr double k_FdlibmAsinPS0 = 1.66666666666666657415e-01; // 0x3FC5555555555555
constexpr double k_FdlibmAsinPS1 = -3.25565818622400915405e-01; // 0xBFD4D61203EB6F7D
constexpr double k_FdlibmAsinPS2 = 2.01212532134862925881e-01; // 0x3FC9C1550E884455
constexpr double k_FdlibmAsinPS3 = -4.00555345006794114027e-02; // 0xBFA48228B5688F3B
constexpr double k_FdlibmAsinPS4 = 7.91534994289814532176e-04; // 0x3F49EFE07501B288
constexpr double k_FdlibmAsinPS5 = 3.47933107596021167570e-05; // 0x3F023DE10DFDF709
constexpr double k_FdlibmAsinQS1 = -2.40339491173441421878e+00; // 0xC0033A271C8A2D4B
constexpr double k_FdlibmAsinQS2 = 2.02094576023350569471e+00; // 0x40002AE59C598AC8
constexpr double k_FdlibmAsinQS3 = -6.88283971605453293030e-01; // 0xBFE6066C1B8D0159
constexpr double k_FdlibmAsinQS4 = 7.70381505559019352791e-02; // 0x3FB3B8C5B12E9282

// s_atan.c, valid for |t| < 7/16. The low part of pi/4 is atanlo[1].
constexpr double k_FdlibmPio4Lo = 3.06161699786838301793e-17;  // 0x3C81A62633145C07
constexpr double k_FdlibmAtanT0 = 3.33333333333329318027e-01;  // 0x3FD555555555550D
constexpr double k_FdlibmAtanT1 = -1.99999999998764832476e-01; // 0xBFC999999998EBC4
constexpr double k_FdlibmAtanT2 = 1.42857142725034663711e-01;  // 0x3FC24924920083FF
constexpr double k_FdlibmAtanT3 = -1.11111104054623557880e-01; // 0xBFBC71C6FE231671
constexpr double k_FdlibmAtanT4 = 9.09088713343650656196e-02;  // 0x3FB745CDC54C206E
constexpr double k_FdlibmAtanT5 = -7.69187620504482999495e-02; // 0xBFB3B0F2AF749A6D
constexpr double k_FdlibmAtanT6 = 6.66107313738753120669e-02;  // 0x3FB10D66A0D03D51
constexpr double k_FdlibmAtanT7 = -5.83357013379057348645e-02; // 0xBFADDE2D52DEFD9A
constexpr double k_FdlibmAtanT8 = 4.97687799461593236017e-02;  // 0x3FA97B4B24760DEB
constexpr double k_FdlibmAtanT9 = -3.65315727442169155270e-02; // 0xBFA2B4442C6A6C2F
constexpr double k_FdlibmAtanT10 = 1.62858201153657823623e-02; // 0x3F90AD3AE322DA11

// ours: the point where atan2 moves to the (min - max) / (min + max) form
constexpr double k_TanPiOver8 = 4.14213562373095048802e-01;

}

#endif // !DIAMONDDOGS_MATH_POLYNOMIALS_HPP
