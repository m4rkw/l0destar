/*
 * Parked delivery retry, the pure parts (checked on the host:
 * tests/test_parked_retry.py).
 *
 * do_sleep() delivers the backlog as the car parks.  On a lossy cell the modem
 * stays registered but nothing is answered, and the ignition-off record used to
 * wait for the next timed report.  With a window set, the sleep loop keeps the
 * radio up and sends the backlog again every `spacing` seconds until it is
 * empty, the registration goes, or the window ends.
 */
#ifndef PARKED_RETRY_CORE_H
#define PARKED_RETRY_CORE_H

#include <stdbool.h>
#include <stdint.h>

struct parked_retry {
	bool    active;
	int64_t end_ms;     /* the window ends */
	int64_t next_ms;    /* the next send is due */
};

enum parked_retry_act {
	PARKED_RETRY_IDLE,      /* not running */
	PARKED_RETRY_WAIT,      /* nothing due yet */
	PARKED_RETRY_SEND,      /* deliver the backlog now */
	PARKED_RETRY_DONE,      /* the backlog is empty: stop */
	PARKED_RETRY_LOST,      /* registration gone: stop, the unregistered path owns it */
	PARKED_RETRY_EXPIRED,   /* window over, records still held: stop */
};

/* Starts a window (0 or less: stays off).  The first send is one spacing on:
 * the delivery that left the records unanswered has only just finished. */
static inline void parked_retry_start(struct parked_retry *r, int64_t now_ms,
				      int window_s, int spacing_s)
{
	r->active = window_s > 0 && spacing_s > 0;
	r->end_ms = now_ms + (int64_t)window_s * 1000;
	r->next_ms = now_ms + (int64_t)spacing_s * 1000;
}

/* What this pass does.  Any answer but IDLE, WAIT and SEND has stopped the
 * retry; SEND books the next one. */
static inline enum parked_retry_act parked_retry_poll(struct parked_retry *r,
						      int64_t now_ms,
						      bool registered,
						      int backlog,
						      int spacing_s)
{
	if (!r->active) {
		return PARKED_RETRY_IDLE;
	}
	if (backlog <= 0) {
		r->active = false;
		return PARKED_RETRY_DONE;
	}
	if (!registered) {
		r->active = false;
		return PARKED_RETRY_LOST;
	}
	if (now_ms >= r->end_ms) {
		r->active = false;
		return PARKED_RETRY_EXPIRED;
	}
	if (now_ms < r->next_ms) {
		return PARKED_RETRY_WAIT;
	}
	r->next_ms = now_ms + (int64_t)spacing_s * 1000;
	return PARKED_RETRY_SEND;
}

/* Seconds until the loop must look again, at least 1; 0 when not running. */
static inline int parked_retry_wait_s(const struct parked_retry *r, int64_t now_ms)
{
	if (!r->active) {
		return 0;
	}
	int64_t at = r->next_ms < r->end_ms ? r->next_ms : r->end_ms;
	int64_t ms = at - now_ms;

	return ms <= 0 ? 1 : (int)((ms + 999) / 1000);
}

/*
 * The later attempts.  When the window above ends with records still held,
 * the modem goes down and the backlog is tried again at fixed offsets from the
 * stay's start: the window's length plus the running total of a list of gaps
 * (10,15,15 minutes after a 5 minute window: 15, 30 and 45 minutes in).  Times
 * are absolute, so a slow attempt does not move the next one, and none of this
 * touches the timed report's countdown (main.c takes the time an attempt cost
 * back off it).  An attempt due within `skip_s` of the timed report is dropped.
 */
#define PARKED_BACKOFF_MAX 6

struct parked_backoff {
	bool    active;
	int     n;
	int     next;
	int64_t at_ms[PARKED_BACKOFF_MAX];
};

enum parked_backoff_act {
	PARKED_BACKOFF_IDLE,       /* not running */
	PARKED_BACKOFF_WAIT,       /* nothing due yet */
	PARKED_BACKOFF_ATTEMPT,    /* bring the radio up and deliver now */
	PARKED_BACKOFF_LAST,       /* the same, and it is the last one */
	PARKED_BACKOFF_DONE,       /* the backlog is empty: stop */
	PARKED_BACKOFF_EXHAUSTED,  /* the rest were dropped, records still held */
};

/* "10,15,15" (minutes) to gaps in seconds.  Stops at the first entry that is
 * not a positive number; returns how many were read (0 = no later attempts). */
static inline int parked_backoff_parse(const char *s, int *gaps_s, int max)
{
	int n = 0;

	while (s && *s && n < max) {
		long v = 0;
		int digits = 0;

		while (*s >= '0' && *s <= '9' && v < 100000) {
			v = v * 10 + (*s++ - '0');
			digits++;
		}
		if (!digits || v <= 0 || (*s != ',' && *s != '\0')) {
			break;
		}
		gaps_s[n++] = (int)(v * 60);
		if (*s == ',') {
			s++;
		}
	}
	return n;
}

/* anchor_ms: when the stay began (the timed countdown's start). */
static inline void parked_backoff_start(struct parked_backoff *b, int64_t anchor_ms,
					int window_s, const int *gaps_s, int n)
{
	int64_t t = anchor_ms + (int64_t)window_s * 1000;

	b->n = 0;
	b->next = 0;
	for (int i = 0; i < n && i < PARKED_BACKOFF_MAX; i++) {
		t += (int64_t)gaps_s[i] * 1000;
		b->at_ms[b->n++] = t;
	}
	b->active = window_s > 0 && b->n > 0;
}

/* to_timed_s: seconds to the next timed report (a big number if none). */
static inline enum parked_backoff_act parked_backoff_poll(struct parked_backoff *b,
							  int64_t now_ms, int backlog,
							  int to_timed_s, int skip_s)
{
	if (!b->active) {
		return PARKED_BACKOFF_IDLE;
	}
	if (backlog <= 0) {
		b->active = false;
		return PARKED_BACKOFF_DONE;
	}
	while (b->next < b->n && now_ms >= b->at_ms[b->next]) {
		/* Late for it (the loop was busy): only the latest due one runs. */
		bool later_due = b->next + 1 < b->n && now_ms >= b->at_ms[b->next + 1];

		if (!later_due && to_timed_s > skip_s) {
			enum parked_backoff_act a = b->next + 1 == b->n
						    ? PARKED_BACKOFF_LAST : PARKED_BACKOFF_ATTEMPT;

			b->next++;
			if (a == PARKED_BACKOFF_LAST) {
				b->active = false;
			}
			return a;
		}
		b->next++;
	}
	if (b->next >= b->n) {
		b->active = false;
		return PARKED_BACKOFF_EXHAUSTED;
	}
	return PARKED_BACKOFF_WAIT;
}

/* Seconds until the next attempt is due, at least 1; 0 when not running. */
static inline int parked_backoff_wait_s(const struct parked_backoff *b, int64_t now_ms)
{
	if (!b->active || b->next >= b->n) {
		return 0;
	}
	int64_t ms = b->at_ms[b->next] - now_ms;

	return ms <= 0 ? 1 : (int)((ms + 999) / 1000);
}

#endif
