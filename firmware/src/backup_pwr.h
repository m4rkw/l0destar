/*
 * BACKUP_PWR (v5.0p2), the signal that enables the backup boost: high once the
 * car supply is under about 10.1 V, low again above about 11.2 V.  When the
 * sleep loop wakes on it, and what a level means.  Pure C with no Zephyr
 * includes, so it is checked on the host: tests/test_backup_pwr.py.
 *
 * The signal only says when to look.  Whether the unit is on the backup supply
 * is the rail reading's to say, as with the inline module (battery_on_backup):
 * the comparator trips while a weak car battery may still be feeding the rail,
 * and its high level is the cell's voltage, which sags as the cell runs out.
 *
 * The loop waits for the signal to leave the level it last acted on, so a
 * level that stays put wakes it once.  A signal that will not stay put (a
 * supply hovering at the threshold, a worn cell's high at the input's own)
 * must not keep the unit awake: after BKP_PWR_BURST changes in
 * BKP_PWR_BURST_MS it is left alone for BKP_PWR_HOLD_MS, with the loop's rail
 * check still running, and then looked at again.
 */
#ifndef BACKUP_PWR_H
#define BACKUP_PWR_H

#include <stdbool.h>
#include <stdint.h>

#define BKP_PWR_BURST       6
#define BKP_PWR_BURST_MS    60000
#define BKP_PWR_HOLD_MS     60000

struct bkp_pwr {
	bool    handled;	/* the level last acted on */
	uint8_t changes;	/* in the burst window that began at first_ms */
	int64_t first_ms;
	int64_t hold_until_ms;
};

/* Entering sleep.  on_backup: the unit already knows it is on the backup
 * supply, so a high level is no news and a low one is. */
static inline void bkp_pwr_start(struct bkp_pwr *b, bool on_backup)
{
	b->handled = on_backup;
	b->changes = 0;
	b->first_ms = 0;
	b->hold_until_ms = 0;
}

/* Whether the signal is being watched at all. */
static inline bool bkp_pwr_watched(const struct bkp_pwr *b, int64_t now_ms)
{
	return now_ms >= b->hold_until_ms;
}

/* A change still to be acted on. */
static inline bool bkp_pwr_pending(const struct bkp_pwr *b, bool level,
				   int64_t now_ms)
{
	return bkp_pwr_watched(b, now_ms) && level != b->handled;
}

/* The loop is acting on a pending change to `level`.  True when that change
 * was one too many and the signal is now left alone for a while. */
static inline bool bkp_pwr_take(struct bkp_pwr *b, bool level, int64_t now_ms)
{
	b->handled = level;
	if (b->changes == 0 || now_ms - b->first_ms > BKP_PWR_BURST_MS) {
		b->first_ms = now_ms;
		b->changes = 0;
	}
	if (++b->changes < BKP_PWR_BURST) {
		return false;
	}
	b->changes = 0;
	b->hold_until_ms = now_ms + BKP_PWR_HOLD_MS;
	return true;
}

/* A wait of `secs`, cut short to the end of a hold-off. */
static inline int bkp_pwr_wait_s(const struct bkp_pwr *b, int64_t now_ms, int secs)
{
	if (bkp_pwr_watched(b, now_ms)) {
		return secs;
	}

	int64_t left = (b->hold_until_ms - now_ms + 999) / 1000;

	return left < secs ? (int)left : secs;
}

enum bkp_pwr_look {
	BKP_PWR_LOOK_NONE,	/* nothing the loop does not already know */
	BKP_PWR_LOOK_CUT,	/* watch the rail for the car supply going */
	BKP_PWR_LOOK_RESTORE,	/* ... or for it being back */
};

static inline enum bkp_pwr_look bkp_pwr_look_for(bool level, bool on_backup)
{
	if (level && !on_backup) {
		return BKP_PWR_LOOK_CUT;
	}
	if (!level && on_backup) {
		return BKP_PWR_LOOK_RESTORE;
	}
	return BKP_PWR_LOOK_NONE;
}

#endif
