// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_MESH_LAYOUT_H
#define ALCHEMILLA_MESH_LAYOUT_H

#include "core/cpu.h"

#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/** First byte past the largest structure offset a layout may give. */
#define MESH_LAYOUT_OFFSET_END 4096u

/** The numbers of a layout: byte offsets of words in the two structures, then quantisation register values. */
typedef enum {
    MESH_SKIN_WEIGHTS,
    MESH_SKIN_INDICES,
    MESH_STREAMS_OUT_POSITIONS,
    MESH_STREAMS_OUT_NORMALS,
    MESH_STREAMS_IN_POSITIONS,
    MESH_STREAMS_IN_NORMALS,
    MESH_STREAMS_POSITION_SIZE,
    MESH_STREAMS_NORMAL_SIZE,
    MESH_STREAMS_NORMAL_GAP,
    MESH_STREAMS_COUNT,
    MESH_GQR_WEIGHTS,
    MESH_GQR_POSITIONS,
    MESH_GQR_NORMALS,
    MESH_LAYOUT_LABELS,
} MeshLayoutLabel;

/** The words of a structure that a layout names: offset of the first one and bytes up to the end of the last one. */
typedef struct {
    u32 first;
    u32 size;
} MeshSpan;

/** A loaded layout: the value of each label and the span of each structure. */
typedef struct {
    u32 value[MESH_LAYOUT_LABELS];
    MeshSpan skin;
    MeshSpan streams;
} MeshLayout;

/**
 * Reads a layout of "label = number" lines from file. '#' starts a comment, blank lines are ignored, numbers are
 * decimal or start with 0x. Every label must appear once; an offset must be a multiple of 4 below
 * MESH_LAYOUT_OFFSET_END that no other label of its structure has. Returns false on the first fault, with the reason
 * (never a value) in error.
 */
bool mesh_layout_read(MeshLayout* layout, FILE* file, char* error, size_t error_size);

/** mesh_layout_read for the file at path; a file that cannot be opened is a fault. */
bool mesh_layout_load(MeshLayout* layout, const char* path, char* error, size_t error_size);

/** Returns the name of a label as written in a layout file. */
const char* mesh_layout_label_name(MeshLayoutLabel label);

#ifdef __cplusplus
}
#endif

#endif
