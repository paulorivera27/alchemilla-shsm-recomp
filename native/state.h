// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_STATE_H
#define THAWMERE_STATE_H

#include "state_io.h"

#ifdef __cplusplus
extern "C" {
#endif

/** True while a save or a load is asked for; the run loop then calls state_poll between two steps. */
extern bool g_state_wanted;

/**
 * Prepares save states for the game disc_id. runner_state moves what the run loop keeps for itself. Reads
 * THAWMERE_STATE_LOAD, a state file to go on from once the game has started its libraries, and THAWMERE_STATE_SAVE,
 * "retrace:file", a state to save at the first quiet moment from that retrace on.
 *
 * States are files in $XDG_DATA_HOME/Thawmere/states (else ~/.local/share/Thawmere/states), one per slot, 1 to 9. A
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
