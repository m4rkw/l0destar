/*
 * Installation mode (APP_INSTALL_MODE): for changing a unit's carrier board.
 * The unit sleeps with everything off for an hour; a power cycle in that hour
 * is taken to be the swap, and it then installs the firmware for the board
 * configured on the server.  See install.c.
 */
#ifndef INSTALL_H_
#define INSTALL_H_

#include <stdbool.h>
#include <zephyr/kernel.h>
#include "install_core.h"

#if IS_ENABLED(CONFIG_APP_INSTALL_MODE)

/* This boot is a unit in the mode.  Readable from SYS_INIT on (TF-M is up by
 * then); the first call notes a power-on reset. */
bool install_held_boot(void);
/* In the mode, and there has been a power-on reset since entering it: the board
 * under the module may be another one, and none of its GPIOs may be touched. */
bool install_swapped(void);
/* In cmd_run: takes any im= item out of the reply and notes a request. */
void install_take_token(char *cmd);
/* A request to enter the mode is waiting to be acted on. */
bool install_pending(void);
/* The mode is running: replies are the install exchange's business only. */
bool install_running(void);
/* Takes up the waiting request and stores it.  False, having told the server
 * why, if it cannot be. */
bool install_accept(void);
/* The mode itself; leaves only by restarting.  first: entered by this boot,
 * from the running tracker.  Unless install_swapped(), the caller has parked
 * the board hardware. */
FUNC_NORETURN void install_run(bool first);
/* Bring-up is complete and the image confirmed: an installation that brought
 * this image here is over. */
void install_boot_complete(void);
/* Sends an expiry the server has not been sent, if there is one.  Call where
 * there is a link. */
void install_report_flush(void);

#else

static inline bool install_held_boot(void) { return false; }
/* Taken out all the same, so the rest of the reply is as without it. */
static inline void install_take_token(char *cmd)
{
	struct install_token t;

	(void)install_take_im(cmd, &t);
}
static inline bool install_pending(void) { return false; }
static inline bool install_running(void) { return false; }
static inline void install_boot_complete(void) { }
static inline void install_report_flush(void) { }

#endif
#endif
