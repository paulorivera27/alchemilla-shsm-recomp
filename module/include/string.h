// SPDX-License-Identifier: GPL-3.0-or-later
/** @file The declarations of the C library that a game module uses, for a compiler without the system's headers. */
#pragma once
#include <stddef.h>
void* memcpy(void* restrict to, const void* restrict from, size_t size);
void* memmove(void* to, const void* from, size_t size);
void* memset(void* to, int value, size_t size);
int memcmp(const void* a, const void* b, size_t size);
size_t strlen(const char* text);
int strcmp(const char* a, const char* b);
