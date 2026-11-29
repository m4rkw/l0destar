/*
 * The TCA6408A I2C expander (v5.0p2, CONFIG_APP_BOARD_HAS_IO_EXPANDER), on the
 * bit-banged bus the INA and the accelerometer share.  Main thread only, like
 * every other user of that bus.  Wiring and port set-up: io_exp_core.h.
 */
#ifndef IO_EXP_H_
#define IO_EXP_H_

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include "io_exp_core.h"

#ifdef CONFIG_APP_BOARD_HAS_IO_EXPANDER

/* Sets the ports up and reads them once.  An expander that does not answer is
 * logged and queued as an alert at APP_HW_FAULT_PRIORITY, and every reading
 * after that fails. */
int  io_exp_init(struct io_exp_setup setup);
bool io_exp_ok(void);
/* The level of an IO_EXP_SENSE() port, or -errno. */
int  io_exp_get(int sense);
/* Releases EXP_INT if the expander is holding it low, by reading the input
 * port.  For the sleep waits. */
void io_exp_int_clear(void);

#else

static inline bool io_exp_ok(void) { return false; }
static inline int io_exp_get(int sense) { (void)sense; return -ENODEV; }
static inline void io_exp_int_clear(void) {}

#endif

#endif
