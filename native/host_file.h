// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_HOST_FILE_H
#define ALCHEMILLA_HOST_FILE_H

#include <stddef.h>
#include <stdint.h>

/**
 * Reads the whole file at path, of 1 to max bytes, into a malloc'd buffer and stores its length in size. Returns NULL,
 * with size 0, for any other file.
 */
uint8_t* host_file_read(const char* path, size_t max, size_t* size);

#endif
