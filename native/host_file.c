// SPDX-License-Identifier: GPL-3.0-or-later
#include "host_file.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>

uint8_t* host_file_read(const char* path, size_t max, size_t* size) {
    *size = 0;
    FILE* file = fopen(path, "rb");
    if (!file)
        return NULL;
    uint8_t* data = NULL;
    const off_t length = fseeko(file, 0, SEEK_END) == 0 ? ftello(file) : 0;
    if (length > 0 && (uintmax_t)length <= max && fseeko(file, 0, SEEK_SET) == 0)
        data = malloc((size_t)length);
    if (data && fread(data, 1, (size_t)length, file) != (size_t)length) {
        free(data);
        data = NULL;
    }
    fclose(file);
    if (data)
        *size = (size_t)length;
    return data;
}
