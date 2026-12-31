// SPDX-License-Identifier: GPL-3.0-or-later
/** @file The declarations of the C library that a game module uses, for a compiler without the system's headers. */
#pragma once
#define NAN __builtin_nanf("")
#define INFINITY __builtin_inff()
#define isnan(x) __builtin_isnan(x)
#define isinf(x) __builtin_isinf_sign(x)
#define isfinite(x) __builtin_isfinite(x)
#define signbit(x) __builtin_signbit(x)
#define fpclassify(x) __builtin_fpclassify(0, 1, 4, 3, 2, x)
double ceil(double x);
double fabs(double x);
double floor(double x);
double fma(double x, double y, double z);
double fmod(double x, double y);
double ldexp(double x, int exponent);
float ldexpf(float x, int exponent);
double trunc(double x);
