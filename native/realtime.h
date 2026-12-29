// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_REALTIME_H
#define ALCHEMILLA_REALTIME_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Starts real-time output for the window mode: reads ALCHEMILLA_PACE (unset, empty or 1 paces retraces to the wall
 * clock, 0 runs unpaced, anything else is reported and paced) and opens the default playback device through SDL for the
 * sink's samples, at the volume ALCHEMILLA_VOLUME gives (player_options.h); a capture of the sink keeps its own level.
 * A device that cannot open is reported and the run goes on silent. Call after the window exists.
 */
void realtime_start(void);

/** Waits, when paced, until retrace's place on the wall clock and logs each restart. For the retrace observer. */
void realtime_retrace(uint64_t retrace);

/** Removes the live output and closes the device; safe to call when nothing was started. Call before SDL shuts down. */
void realtime_stop(void);

/** Prints the pacing and live output counts; prints nothing when realtime_start was not called. */
void realtime_report(void);

/** Sets the volume of the live output to 0 to 100 percent; does nothing without a playback device. */
void realtime_set_volume(uint32_t percent);

/** Starts the pace afresh at the next retrace and drops the queued audio, for a jump to another point of the game. */
void realtime_restart(void);

#ifdef __cplusplus
}
#endif

#endif
