// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_STATE_IO_H
#define ALCHEMILLA_STATE_IO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define STATE_NAME_MAX 16u

/**
 * One pass over the state of the run's modules, writing it to memory or reading it back. A module describes its state
 * once, in one function that calls state_bytes for every value in a fixed order; the same function saves and loads.
 */
typedef struct StateIo {
    bool loading;
    bool failed;
    uint8_t* data;
    size_t size;
    size_t capacity;
    size_t at;
    size_t section_end;
} StateIo;

/** Prepares io to save into a buffer it owns; free it with state_io_free. */
void state_io_save(StateIo* io);

/** Prepares io to load from size bytes at data, which stay the caller's and are not changed. */
void state_io_load(StateIo* io, const uint8_t* data, size_t size);

/** Frees the buffer of a saving io. */
void state_io_free(StateIo* io);

/** Returns true when io loads: values passed to state_bytes are overwritten. */
bool state_loading(const StateIo* io);

/** Returns false once a value could not be saved or loaded; every later call then does nothing. */
bool state_ok(const StateIo* io);

/** Marks the pass as failed: the state read does not make sense to the module. */
void state_fail(StateIo* io);

/**
 * Begins the section of a module, named with at most STATE_NAME_MAX - 1 characters. When loading, fails unless the next
 * section has this name and version.
 */
void state_begin(StateIo* io, const char* name, uint32_t version);

/** Ends the section begun last. When loading, fails unless all of it was read. */
void state_end(StateIo* io);

/** Saves size bytes at value, or loads them into it. A failed load leaves value as it was. */
void state_bytes(StateIo* io, void* value, size_t size);

/** As state_bytes for a bool: a load refuses a byte that is neither 0 nor 1. */
void state_bool(StateIo* io, void* value, size_t size);

/**
 * Returns whether the state of size bytes at data has the sections of like, a finished save, in the same order and
 * versions. Their sizes may differ.
 */
bool state_same_sections(const StateIo* like, const uint8_t* data, size_t size);

#ifdef __cplusplus
}

/** Chooses the function STATE_VALUE calls. */
template <typename T> inline void state_value_of(StateIo* io, T& value) {
    state_bytes(io, &value, sizeof(value));
}
template <> inline void state_value_of<bool>(StateIo* io, bool& value) {
    state_bool(io, &value, sizeof(value));
}
#define STATE_VALUE(io, value) state_value_of((io), (value))
#else
/** Saves or loads a variable or array; never one that holds host pointers. */
#define STATE_VALUE(io, value)                                                                                         \
    _Generic(&(value), bool*: state_bool, default: state_bytes)((io), &(value), sizeof(value))
#endif

#endif
