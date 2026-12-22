/*
 * Whether a parked report searches for a GNSS fix or goes from the stored
 * position.  Pure logic, checked on the host: tests/test_fix_search.py.
 */
#ifndef FIX_SEARCH_H
#define FIX_SEARCH_H

#include <stdbool.h>

enum fix_search {
	FIX_SEARCH_NONE,	/* the stored position */
	FIX_SEARCH_NORMAL,	/* the ordinary wait; no fix, no record */
	FIX_SEARCH_BACKUP,	/* the backup wait, then the stored position */
};

struct fix_search_in {
	bool on_backup;		/* the backup cell carries the tracker */
	bool cut_report;	/* the report announcing the cut itself */
	bool registered;
	bool own_receiver;	/* GNSS does not share the modem's radio */
	bool wanted;		/* moved, or a fix was asked for */
	bool first_fix_due;	/* no position since boot, and its back-off is up */
};

/* With the car's supply cut there is no ignition line or OBD, so nothing says
 * whether the vehicle is moving: every report on backup power looks for where
 * it is.  Not the one announcing the cut, which must not wait for a fix.  Out
 * of coverage a receiver of its own still searches and the fix goes to the
 * backlog; the modem's cannot while the radio looks for a network. */
static inline enum fix_search fix_search_for(const struct fix_search_in *in)
{
	if (in->on_backup && !in->cut_report &&
	    (in->registered || in->own_receiver)) {
		return FIX_SEARCH_BACKUP;
	}
	if (in->registered && (in->wanted || in->first_fix_due)) {
		return FIX_SEARCH_NORMAL;
	}
	return FIX_SEARCH_NONE;
}

#endif /* FIX_SEARCH_H */
