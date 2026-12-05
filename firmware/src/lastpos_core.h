/*
 * The last good GNSS position, kept across software, watchdog and fatal-error
 * resets (not power loss) so a unit that has just rebooted can still report where it was (a stale, cl=1
 * record) instead of a position-less one.  Pure C with no Zephyr includes, so
 * it is checked on the host: tests/test_lastpos.py.  Storage is lastpos.c.
 *
 * Positions are held as signed micro-degrees (the record's "%.6f" precision),
 * altitude in decimetres and heading in tenths of a degree.
 */
#ifndef LASTPOS_CORE_H
#define LASTPOS_CORE_H

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LP_VERSION        1
/* Marks a __noinit store as written by this code; power-on RAM is random. */
#define LP_MAGIC          0x10DE1A57u

struct lp_pos {
	uint8_t  version;
	uint8_t  pad;
	int16_t  alt_dm;
	uint16_t hdg_d10;
	int32_t  lat_e6;
	int32_t  lon_e6;
};

/* "%.6f" text into out (16 bytes) from micro-degrees. */
static inline void lp_fmt(int32_t e6, char *out, size_t size)
{
	int64_t v = e6;
	const char *sign = "";

	if (v < 0) {
		sign = "-";
		v = -v;
	}
	snprintf(out, size, "%s%lld.%06lld", sign, (long long)(v / 1000000),
		 (long long)(v % 1000000));
}

/* The record's text lat/lon and altitude/heading into a stored position.
 * False for text that is empty, malformed or out of range. */
static inline int lp_from_text(const char *lat, const char *lon, float alt_m,
			       float hdg_deg, struct lp_pos *out)
{
	char *end;
	double la, lo;

	if (!lat || !lon || !lat[0] || !lon[0]) {
		return 0;
	}
	la = strtod(lat, &end);
	if (*end != '\0' || la < -90.0 || la > 90.0) {
		return 0;
	}
	lo = strtod(lon, &end);
	if (*end != '\0' || lo < -180.0 || lo > 180.0) {
		return 0;
	}
	if (alt_m < -3000.0f || alt_m > 3000.0f) {
		alt_m = 0.0f;
	}
	if (hdg_deg < 0.0f || hdg_deg >= 360.0f) {
		hdg_deg = 0.0f;
	}
	memset(out, 0, sizeof(*out));
	out->version = LP_VERSION;
	out->lat_e6 = (int32_t)llround(la * 1e6);
	out->lon_e6 = (int32_t)llround(lo * 1e6);
	out->alt_dm = (int16_t)lroundf(alt_m * 10.0f);
	out->hdg_d10 = (uint16_t)lroundf(hdg_deg * 10.0f);
	return 1;
}

/* A stored position is only used if it is a version this build knows and in
 * range; anything else (a torn or foreign blob) reads as none. */
static inline int lp_valid(const struct lp_pos *p)
{
	return p->version == LP_VERSION &&
	       p->lat_e6 >= -90000000 && p->lat_e6 <= 90000000 &&
	       p->lon_e6 >= -180000000 && p->lon_e6 <= 180000000;
}

/* The position as held in __noinit RAM: magic and a checksum over the
 * position, so RAM left undefined by a power-on or a pin reset, or torn by a
 * reset mid-write, reads as none. */
struct lp_store {
	uint32_t       magic;
	struct lp_pos  pos;
	uint32_t       sum;
};

/* FNV-1a over the position's 16 bytes (no padding in struct lp_pos). */
static inline uint32_t lp_sum(const struct lp_pos *p)
{
	const uint8_t *b = (const uint8_t *)p;
	uint32_t h = 2166136261u;

	for (size_t i = 0; i < sizeof(*p); i++) {
		h = (h ^ b[i]) * 16777619u;
	}
	return h;
}

/* Store p: the sum goes last, so an interrupted write fails the check. */
static inline void lp_store_put(volatile struct lp_store *s,
				const struct lp_pos *p)
{
	struct lp_store t;

	t.magic = LP_MAGIC;
	t.pos = *p;
	t.sum = lp_sum(p);
	s->sum = ~t.sum;
	s->magic = t.magic;
	s->pos = t.pos;
	s->sum = t.sum;
}

/* Whether the store holds a position this code wrote, and it is in range. */
static inline int lp_store_ok(const struct lp_store *s)
{
	return s->magic == LP_MAGIC && s->sum == lp_sum(&s->pos) &&
	       lp_valid(&s->pos);
}

#endif
