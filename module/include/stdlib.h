// SPDX-License-Identifier: GPL-3.0-or-later
/** @file The declarations of the C library that a game module uses, for a compiler without the system's headers. */
#pragma once
#include <stddef.h>
void* malloc(size_t size);
void* calloc(size_t count, size_t size);
void free(void* memory);
_Noreturn void abort(void);
