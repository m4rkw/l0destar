/*
 * The two low-side outputs, EXTIO1 and EXTIO2 (v5.0p2,
 * CONFIG_APP_BOARD_HAS_EXTIO): a 2N7002 each, its gate on an nRF pin through
 * 1K with 100K to ground, so an undriven pin is an output that is off.  The
 * server switches them with the xe1/xe2 tunables.
 */
#ifndef EXTIO_H_
#define EXTIO_H_

#include <stdbool.h>

/* Both off, driven.  Once at boot. */
void extio_init(void);

/* output is 1 or 2.  The pin holds its level through sleep; a reset releases
 * it, which turns the output off.  Does nothing for a pin set to -1. */
void extio_set(int output, bool on);

#endif
