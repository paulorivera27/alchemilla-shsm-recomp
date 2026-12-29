// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_GX_HOOKS_H
#define ALCHEMILLA_GX_HOOKS_H

#include "core/cpu.h"
#include "state_io.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Starts the shadow comparison of the graphics library: each hooked SDK graphics function still runs in the game,
 * Aurora's graphics API gets the same call, and the registers the two command streams produce are compared at each
 * draw and display-list call. Only names in the verified map at the symbol map's address are hooked; others are
 * reported. The layout file (key = value) supplies the library range, the state block pointer and the state words
 * the handlers read. Settings: ALCHEMILLA_GX_OMIT (comma-separated names left unhooked), ALCHEMILLA_GX_DUMP_AT=n and
 * ALCHEMILLA_GX_DUMP_COUNT (default 60, at most 1000000) to print both streams from compare point n - 3. The viewport
 * z scale and offset are read once, at the first viewport call. Returns false when a file cannot be read, a layout
 * key is missing or wrong (the optional by-name keys included) or GXInit cannot be hooked. Needs no window.
 */
bool gx_shadow_init(CPUState* cpu, const SymMap* map, const char* verified_map_path, const char* layout_path);

/**
 * Reads the render mode offsets of a graphics layout file (rm_tv_mode, rm_fb_width and rm_efb_height, validated as the
 * layout loader does). Returns false, after reporting the problem on stderr, when the file cannot be read or the three
 * keys are not all present and valid; the other keys are not checked.
 */
bool gx_layout_render_mode(const char* layout_path, u32* tv_mode, u32* fb_width, u32* efb_height);

/**
 * Returns whether ALCHEMILLA_GX_BYNAME asks for the by-name mode: 1 on, 0 off; unset or empty gives fallback (on for
 * ALCHEMILLA_GX=aurora, off for shadow); any other value is reported and gives fallback.
 */
bool gx_byname_requested(bool fallback);

/** Returns whether the GX library runs by name (the by-name mode of ALCHEMILLA_GX=aurora). */
bool gx_byname_active(void);

/**
 * Starts the by-name mode next to the Aurora window; call it before gx_aurora_init so that a replaced GXCopyDisp
 * presents the frame. Each function in the layout's byname_replace list (and in the verified map at the symbol map's
 * address) is replaced by the matching Aurora graphics API call, whose bytes join the game's pipe bytes in Aurora's
 * command buffer in program order; the game's function does not run. GXInit is hooked to start Aurora's GX state before
 * the game's GXInit runs. A replaced GXBegin is closed with Aurora's GXEnd after the last byte of its vertices (count
 * times the vertex size the CP vertex registers decoded from the bytes sent to Aurora give, or Aurora's API state while
 * that decode is held or stopped). A replaced GXGetProjectionv answers from Aurora's projection. The layout's
 * dirty_state word and dirty_vat byte are checked at GXBegin, GXFlush, GXCallDisplayList, GXSetDrawSync, GXDrawDone and
 * GXAbortFrame and counted when set. GXInit, GXSetMisc, GXLoadTlut, GXClearBoundingBox, GXSetScissorBoxOffset and
 * GXSetZTexture are never replaced. GXLoadTlut is observed when the layout has tlutobj_register: the register value the
 * game leaves in the palette object is recorded under the palette name until the next GXInit and sent with each
 * colour-index texture of that name. GXInvalidateTexAll is observed (when it is in the verified map at the symbol map's
 * address and has no other handler) so that textures are hashed again after it; otherwise a warning says rewritten
 * textures are found once per frame. The synchronisation and FIFO functions are replaced by the native ones of
 * gx_sync.h (the runner then registers none of the gx.h stand-ins), and the write-gather pipe only feeds Aurora
 * (gxfifo_sink_only). The video library is not registered here: the runner registers the native one of vi.h in every
 * Aurora run. Returns false when a file cannot be read, a layout key is wrong, GXBegin is listed without dirty_state,
 * GXInit cannot be hooked, the layout has no FIFO object keys, GXBegin or GXCallDisplayList ends up not replaced, or a
 * native synchronisation or FIFO function cannot be hooked.
 */
bool gx_byname_init(CPUState* cpu, const SymMap* map, const char* verified_map_path, const char* layout_path);

/**
 * In by-name mode, passes one pipe store to Aurora's command buffer (closing an open GXBegin at its vertex byte count)
 * and returns true; otherwise returns false and does nothing.
 */
bool gx_byname_pipe(const u8* data, u32 size);

/**
 * Called before Aurora's command buffer is consumed, emptied or handed to the decode thread: in by-name mode decodes
 * the bytes not yet decoded and starts the next decode at the start of the buffer. A buffer consumed while a GXBegin is
 * still receiving vertex bytes is counted and holds the decode for the rest of the run: the decoded registers would
 * miss that buffer's writes, so replaced GXBegins are then sized from Aurora's API state.
 */
void gx_byname_buffer_consumed(void);

/**
 * How gx_hooks_copy_read_back went: written, refused outside guest memory, or not written over a game write; then the
 * number of outcomes.
 */
enum { GX_READ_BACK_WRITTEN, GX_READ_BACK_REFUSED, GX_READ_BACK_REWRITTEN, GX_READ_BACK_OUTCOMES };

/**
 * Writes a texture copy that Aurora read back to cpu's guest memory at dest, as the hardware writes every copy: rows
 * tile rows of row_bytes from tiles, stride_bytes apart (the copy's registers), else the row stride of the copy
 * recorded there, else packed_bytes (the whole copy's tile row). Refuses a range past the end of guest memory, and
 * memory the game wrote after the copy recorded there. When the recorded copy has the same stride and covers the
 * range, it is fingerprinted again, so its own texels do not count as a rewrite. Returns GX_READ_BACK_WRITTEN,
 * GX_READ_BACK_REFUSED or GX_READ_BACK_REWRITTEN. Any GX mode.
 */
int gx_hooks_copy_read_back(CPUState* cpu, const void* dest, const u8* tiles, u32 row_bytes, u32 rows, u32 stride_bytes,
                            u32 packed_bytes);

/** Returns whether the by-name mode has a replaced GXBegin still receiving vertex bytes. */
bool gx_byname_draw_open(void);

/**
 * Prints the hook, compare and mismatch counts, or in by-name mode the calls replaced per name, the vertex-count and
 * store-origin counters, the texture counters (texture cache invalidations included) and the tripwire count. With
 * ALCHEMILLA_GX_BYNAME=1 the shadow mode becomes the by-name check: Aurora's GXInit runs before the game's, the
 * replaced names pass their calls to Aurora's API while the game's function still runs, its pipe bytes reach only the
 * game's stream, and every other pipe byte reaches both. In both by-name modes a replaced GXBegin is closed after the
 * vertex bytes that the CP vertex registers decoded from the bytes sent to Aurora give, and counts where Aurora's API
 * state gives another size. The check also compares each replaced GXBegin's vertex byte count with the one the game's
 * vertex registers give, and counts pipe stores made from inside replaced functions (the game's functions run there, so
 * the count is not zero). Every mode but by-name compares each GXGetProjectionv result with Aurora's projection and
 * parses each call's game stream after its first draw header too, counting the game bytes parsed there; the check also
 * parses Aurora's stream there and compares the texture copies found, while the plain shadow mode, whose Aurora stream
 * has no vertex bytes, only counts the game's copies there. The shadow and check modes also list the calls per hooked
 * name made from outside the GX library code range and the hooked names with none; the check does not count a call made
 * while a replaced call is still open.
 */
void gx_shadow_report(void);

/**
 * Sets how much of the strength of the game's own film grain is drawn, 0 (none) to 1 (all, the default). By-name mode
 * only, and only when the map names the game's film_grain_draw.
 */
void gx_hooks_set_film_grain(float strength);

/**
 * Returns whether the graphics state cannot be saved or loaded now: outside the by-name mode, inside a draw, or with a
 * command or a display list unfinished. Call with the decoder idle.
 */
bool gx_hooks_busy(void);

/**
 * Saves or loads the graphics state: the records of the by-name library and the registers Aurora holds. A load forgets
 * the texture copies and has every texture read again from guest memory at its next use. Call with the
 * decoder idle and gx_hooks_busy false.
 */
void gx_hooks_state(CPUState* cpu, StateIo* io);

#ifdef __cplusplus
}
#endif

#endif
