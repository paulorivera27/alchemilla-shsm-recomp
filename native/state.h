// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_STATE_H
#define ALCHEMILLA_STATE_H

#include "state_io.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The number of slots; they count from 1. */
#define STATE_SLOTS 9

/** True while a save or a load is asked for; the run loop then calls state_poll between two steps. */
extern bool g_state_wanted;

/**
 * Prepares save states for the game disc_id. runner_state moves what the run loop keeps for itself. Reads
 * ALCHEMILLA_STATE_LOAD, a state file to go on from once the game has started its libraries, and ALCHEMILLA_STATE_SAVE,
 * "retrace:file", a state to save at the first quiet moment from that retrace on.
 *
 * States are files in $XDG_DATA_HOME/Alchemilla/states (else ~/.local/share/Alchemilla/states): <game ID>-<slot>.state,
 * and <game ID>-<slot>-before.state for the one the slot held before. launcher/states.hpp lists them by these names. A
 * state holds the console's memory and the state of every native library; it holds no save files, which stay as they
 * are.
 */
void state_init(const char* disc_id, void (*runner_state)(StateIo* io));

/**
 * Asks for a save to the current slot; the state the slot held is kept beside it as <game ID>-<slot>-before.state.
 * Refused while a load or another save to a slot waits.
 */
void state_request_save(void);

/** Asks for a load from the current slot. Refused while another load or a save to a slot waits. */
void state_request_load(void);

/** Goes to the next slot, 1 after 9, and shows its number. */
void state_next_slot(void);

/**
 * As state_request_save, but to this slot, which becomes the current one. Returns false, and keeps the slot, when it is
 * refused.
 */
bool state_request_save_slot(uint32_t slot);

/**
 * Asks for a load from the file at path and makes slot the current one, unless it is 0. A patient load goes on trying
 * while the game is still starting, as ALCHEMILLA_STATE_LOAD does. Returns false, and keeps the slot, when the file
 * cannot be used or while another load or a save to a slot waits.
 */
bool state_request_load_file(const char* path, uint32_t slot, bool patient);

/** The last text shown to the player about a state; empty before the first. */
const char* state_last_notice(void);

/** The game the states belong to; empty before state_init. */
const char* state_disc_id(void);

/**
 * Carries out what is asked for when the moment is quiet: nothing runs or waits that a state cannot hold. It tries
 * right after each present (each retrace without a window), after a while at every step, and gives up with the reason
 * in the end. After a load that fails the run goes on from where it was; what a state does not hold, such as texture
 * copies, may be made again.
 */
void state_poll(void);

/** Prints the states saved and loaded. */
void state_report(void);

#ifdef __cplusplus
}
#endif

#endif
