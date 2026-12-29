// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_STATE_FILE_H
#define ALCHEMILLA_STATE_FILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Writes size bytes of state at data to path, compressed, with a header that names the format and the game. The file is
 * written beside path and then renamed, so a failure leaves an earlier file as it was; missing folders are made.
 * Returns NULL, or why it could not be written.
 */
const char* state_file_write(const char* path, const char* disc_id, const uint8_t* data, size_t size);

/**
 * Reads the state in path into a new buffer the caller frees. Returns NULL, or why the file cannot be used: missing, no
 * state, of another format or game, cut short or damaged.
 */
const char* state_file_read(const char* path, const char* disc_id, uint8_t** data, size_t* size);

#ifdef __cplusplus
}
#endif

#endif
