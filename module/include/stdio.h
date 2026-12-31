// SPDX-License-Identifier: GPL-3.0-or-later
/** @file The declarations of the C library that a game module uses, for a compiler without the system's headers. */
#pragma once
typedef struct _IO_FILE FILE;
extern FILE* stderr;
#define stderr stderr
int fprintf(FILE* restrict file, const char* restrict format, ...);
