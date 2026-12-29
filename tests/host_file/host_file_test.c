// SPDX-License-Identifier: GPL-3.0-or-later
/** @file Unit tests for the reader of whole files. */
#include "host_file.h"
#include "test_util.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void) {
    char path[] = "/tmp/alchemilla-host-file-XXXXXX";
    const int fd = mkstemp(path);
    if (fd < 0)
        return 2;
    size_t size = 7;
    check(!host_file_read(path, 16, &size) && size == 0, "an empty file is refused");
    check(write(fd, "a\0bcd", 5) == 5, "the file is written");
    close(fd);
    uint8_t* data = host_file_read(path, 5, &size);
    check(data && size == 5 && memcmp(data, "a\0bcd", 5) == 0, "a file of the largest size is read whole");
    free(data);
    check(!host_file_read(path, 4, &size) && size == 0, "a larger file is refused");
    unlink(path);
    check(!host_file_read(path, 16, &size) && size == 0, "a missing file is refused");
    check(!host_file_read("/tmp", 16, &size) && size == 0, "a folder is refused");
    return test_finish("host file test: all checks passed");
}
