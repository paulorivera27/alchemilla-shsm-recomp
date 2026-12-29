// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_NAND_H
#define ALCHEMILLA_NAND_H

#include "core/cpu.h"
#include "state_io.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NAND_FREE_BLOCKS_CEILING 0x00010000u
#define NAND_FREE_INODES_CEILING 0x00010000u

/** Free room on the host store, as the usage checks see it. */
typedef struct NandHostSpace {
    u64 free_bytes;
    u64 free_inodes;
    bool inode_limit;
} NandHostSpace;

/** Fills space with the host's free room; returns 0, or an error number when it cannot be read (space then unused). */
typedef int (*NandSpaceFn)(int root_fd, NandHostSpace* space);

/** Called with the host directory and name of a final entry seen to be a regular file, just before it is opened. */
typedef void (*NandOpenFn)(int dir_fd, const char* name);

/**
 * Chooses the host root from ALCHEMILLA_NAND, or in a play session from the default data directory, opens its
 * directory descriptor and prints the start line. disc_id gives the home directory (its first four characters).
 * An unusable setting leaves the root invalid: the run goes on and every call but NANDInit fails. After the first
 * init it is reported and ignored.
 */
void nand_setup(const char* disc_id, bool play_session);

/**
 * Returns true for a play session, the only run that may use the default root: window mode, no --limit argument and
 * ALCHEMILLA_PAD not set at all.
 */
bool nand_play_session(bool window_mode, bool limit_given);

/** Returns the start line's root text: where the root came from, or why it is invalid. */
const char* nand_root_status(void);

/** Returns true while the root is usable. */
bool nand_root_valid(void);

/**
 * Initialises the library exactly as a NANDInit call does, for the OS start-up stand-ins; counted as "init (start-up)".
 * Before nand_setup the root becomes invalid ("not set up") for the rest of the run. Returns OK.
 */
s32 nand_init_startup(void);

/**
 * Opens a NAND file for reading on behalf of a runner library (never a game call). path is an absolute NAND path,
 * validated as the game's paths are but without the private-area, read and write rules. Needs a usable root, not the
 * first init. Returns a host descriptor (0 or more) open read only at position 0, owned by the caller, or a negative
 * NAND result: FATAL_ERROR (no usable root), INVALID, MAXDEPTH, NOEXISTS, ACCESS (a link in the path, or the final
 * entry is not a regular file), or the mapping of another host error. Never creates anything and takes no handle.
 */
int nand_host_open_read(const char* path);

/** Registers the native NAND library; a name missing from the map is reported once and left to game code. */
void nand_hooks_init(const SymMap* map);

/** Replaces the host free-room query (tests only); NULL restores the file system query. */
void nand_set_space_query(NandSpaceFn fn);

/** Sets a function to run between the look at a final entry and its open (tests only); NULL removes it. */
void nand_set_open_hook(NandOpenFn fn);

/** Returns true while a file is open. A state is neither saved nor loaded then. */
bool nand_busy(void);

/**
 * Saves or loads the permission and attribute bytes the game gave the files it created, which NANDPrivateGetStatus
 * returns and the host's files do not hold. Nothing else is saved; the files stay as they are.
 */
void nand_state(StateIo* io);

/** Prints the count of each call and result. */
void nand_report(void);

/** Closes every handle and the root descriptor and forgets all state, so a new set-up and first init can follow. */
void nand_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif
