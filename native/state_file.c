// SPDX-License-Identifier: GPL-3.0-or-later
#include "state_file.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib-ng.h>

#define STATE_FORMAT 1u
#define STATE_SIZE_MAX (512ull * 1024u * 1024u)
#define PATH_SIZE 4400

static const char g_magic[8] = {'T', 'H', 'W', 'S', 'T', 'A', 'T', 'E'};

typedef struct FileHeader {
    char magic[8];
    uint32_t format;
    uint32_t checksum;
    char disc_id[8];
    uint64_t size;
    uint64_t packed;
} FileHeader;

/** Makes the folders path lies in, open to the user only. */
static void make_folders(const char* path) {
    char folder[PATH_SIZE];
    snprintf(folder, sizeof(folder), "%s", path);
    for (char* p = folder + 1; *p; p++) {
        if (*p != '/')
            continue;
        *p = '\0';
        mkdir(folder, 0700);
        *p = '/';
    }
}

/** Fills the header of a state of size bytes at data that takes packed bytes in the file. */
static FileHeader make_header(const char* disc_id, const uint8_t* data, size_t size, size_t packed) {
    FileHeader header = {.format = STATE_FORMAT, .size = size, .packed = packed};
    memcpy(header.magic, g_magic, sizeof(g_magic));
    snprintf(header.disc_id, sizeof(header.disc_id), "%s", disc_id);
    header.checksum = (uint32_t)zng_crc32_z(0, data, size);
    return header;
}

/** Writes the header and the packed bytes to a new file at path, down to the disk; removes the file on a failure. */
static bool write_file(const char* path, const FileHeader* header, const uint8_t* packed) {
    FILE* file = fopen(path, "wb");
    if (!file)
        return false;
    bool ok =
        fwrite(header, sizeof(*header), 1, file) == 1 && fwrite(packed, 1, header->packed, file) == header->packed;
    ok = fflush(file) == 0 && fsync(fileno(file)) == 0 && ok;
    ok = fclose(file) == 0 && ok;
    if (!ok) {
        const int error = errno;
        unlink(path);
        errno = error;
    }
    return ok;
}

const char* state_file_write(const char* path, const char* disc_id, const uint8_t* data, size_t size) {
    char part[PATH_SIZE + 8];
    if (strlen(path) >= PATH_SIZE)
        return "the path is too long";
    snprintf(part, sizeof(part), "%s.part", path);
    size_t packed_size = zng_compressBound(size);
    uint8_t* packed = malloc(packed_size);
    if (!packed)
        return "out of memory";
    const char* problem = NULL;
    if (zng_compress2(packed, &packed_size, data, size, Z_BEST_SPEED) != Z_OK) {
        problem = "it cannot be compressed";
    } else {
        const FileHeader header = make_header(disc_id, data, size, packed_size);
        make_folders(path);
        if (!write_file(part, &header, packed)) {
            problem = strerror(errno);
        } else if (rename(part, path) != 0) {
            problem = strerror(errno);
            unlink(part);
        }
    }
    free(packed);
    return problem;
}

/** Returns why a state with this header cannot be used for the game disc_id, or NULL. */
static const char* header_problem(const FileHeader* header, const char* disc_id) {
    if (memcmp(header->magic, g_magic, sizeof(g_magic)) != 0)
        return "it is not a save state";
    if (header->format != STATE_FORMAT)
        return "it was written by another version of the program";
    if (strncmp(header->disc_id, disc_id, sizeof(header->disc_id)) != 0)
        return "it belongs to another game";
    if (header->size == 0 || header->size > STATE_SIZE_MAX || header->packed > zng_compressBound(header->size))
        return "it is damaged";
    return NULL;
}

/** Reads and unpacks the bytes that follow the header into data, which holds header->size bytes. */
static const char* read_packed(FILE* file, const FileHeader* header, uint8_t* data) {
    uint8_t* packed = malloc(header->packed ? header->packed : 1u);
    if (!packed)
        return "out of memory";
    const char* problem = NULL;
    size_t size = header->size;
    if (fread(packed, 1, header->packed, file) != header->packed)
        problem = "it is cut short";
    else if (zng_uncompress(data, &size, packed, header->packed) != Z_OK || size != header->size ||
             (uint32_t)zng_crc32_z(0, data, size) != header->checksum)
        problem = "it is damaged";
    free(packed);
    return problem;
}

const char* state_file_read(const char* path, const char* disc_id, uint8_t** data, size_t* size) {
    FILE* file = fopen(path, "rb");
    if (!file)
        return errno == ENOENT ? "there is none" : strerror(errno);
    FileHeader header;
    const char* problem =
        fread(&header, sizeof(header), 1, file) == 1 ? header_problem(&header, disc_id) : "it is not a save state";
    uint8_t* state = NULL;
    if (!problem) {
        state = malloc(header.size);
        problem = state ? read_packed(file, &header, state) : "out of memory";
    }
    fclose(file);
    if (problem) {
        free(state);
        return problem;
    }
    *data = state;
    *size = header.size;
    return NULL;
}
