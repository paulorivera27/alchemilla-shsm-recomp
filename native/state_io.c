// SPDX-License-Identifier: GPL-3.0-or-later
#include "state_io.h"

#include <stdlib.h>
#include <string.h>

/** What precedes the bytes of a section. */
typedef struct SectionHead {
    char name[STATE_NAME_MAX];
    uint32_t version;
    uint32_t size;
} SectionHead;

void state_io_save(StateIo* io) {
    memset(io, 0, sizeof(*io));
}

void state_io_load(StateIo* io, const uint8_t* data, size_t size) {
    memset(io, 0, sizeof(*io));
    io->loading = true;
    io->data = (uint8_t*)data;
    io->size = size;
}

void state_io_free(StateIo* io) {
    if (!io->loading)
        free(io->data);
    memset(io, 0, sizeof(*io));
}

bool state_loading(const StateIo* io) {
    return io->loading;
}

bool state_ok(const StateIo* io) {
    return !io->failed;
}

void state_fail(StateIo* io) {
    io->failed = true;
}

/** Makes room for size more bytes in a saving io. */
static bool reserve(StateIo* io, size_t size) {
    if (size <= io->capacity - io->size)
        return true;
    size_t capacity = io->capacity ? io->capacity : 4096u;
    while (capacity - io->size < size)
        capacity *= 2u;
    uint8_t* grown = (uint8_t*)realloc(io->data, capacity);
    if (!grown)
        return false;
    io->data = grown;
    io->capacity = capacity;
    return true;
}

void state_begin(StateIo* io, const char* name, uint32_t version) {
    SectionHead head = {{0}, version, 0};
    if (io->failed || io->section_end || strlen(name) >= sizeof(head.name)) {
        io->failed = true;
        return;
    }
    memcpy(head.name, name, strlen(name));
    if (!io->loading) {
        io->section_end = SIZE_MAX;
        state_bytes(io, &head, sizeof(head));
        io->at = io->size;
        return;
    }
    SectionHead found;
    if (io->size - io->at < sizeof(found)) {
        io->failed = true;
        return;
    }
    memcpy(&found, io->data + io->at, sizeof(found));
    io->at += sizeof(found);
    if (memcmp(found.name, head.name, sizeof(head.name)) != 0 || found.version != version ||
        found.size > io->size - io->at) {
        io->failed = true;
        return;
    }
    io->section_end = io->at + found.size;
}

void state_end(StateIo* io) {
    if (io->failed)
        return;
    if (io->loading) {
        io->failed = !io->section_end || io->at != io->section_end;
    } else {
        const size_t size = io->size - io->at;
        if (io->section_end != SIZE_MAX || size > UINT32_MAX) {
            io->failed = true;
            return;
        }
        const uint32_t written = (uint32_t)size;
        memcpy(io->data + io->at - sizeof(SectionHead) + offsetof(SectionHead, size), &written, sizeof(written));
    }
    io->section_end = 0;
}

void state_bytes(StateIo* io, void* value, size_t size) {
    if (io->failed || !io->section_end) {
        io->failed = true;
        return;
    }
    if (io->loading) {
        if (size > io->section_end - io->at) {
            io->failed = true;
            return;
        }
        memcpy(value, io->data + io->at, size);
        io->at += size;
        return;
    }
    if (!reserve(io, size)) {
        io->failed = true;
        return;
    }
    memcpy(io->data + io->size, value, size);
    io->size += size;
}

void state_bool(StateIo* io, void* value, size_t size) {
    uint8_t byte = 0;
    if (!io->loading) {
        byte = *(const bool*)value;
        state_bytes(io, &byte, size);
        return;
    }
    state_bytes(io, &byte, size);
    if (io->failed || byte > 1u)
        io->failed = true;
    else
        *(bool*)value = byte != 0;
}

/** Reads the section head at *at of size bytes at data and moves *at past the section; false when it does not fit. */
static bool next_section(const uint8_t* data, size_t size, size_t* at, SectionHead* head) {
    if (size - *at < sizeof(*head))
        return false;
    memcpy(head, data + *at, sizeof(*head));
    *at += sizeof(*head);
    if (head->size > size - *at)
        return false;
    *at += head->size;
    return true;
}

bool state_same_sections(const StateIo* like, const uint8_t* data, size_t size) {
    size_t at = 0;
    size_t like_at = 0;
    while (like_at < like->size) {
        SectionHead wanted;
        SectionHead found;
        if (!next_section(like->data, like->size, &like_at, &wanted) || !next_section(data, size, &at, &found) ||
            memcmp(wanted.name, found.name, sizeof(wanted.name)) != 0 || wanted.version != found.version)
            return false;
    }
    return at == size;
}
