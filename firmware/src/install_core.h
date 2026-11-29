/*
 * Installation mode, the pure parts (checked on the host: tests/test_install.py):
 * the im= reply token, the record kept in internal storage, what a boot and a
 * server instruction mean, whether the carrier has been swapped and which
 * published image counts.  See install.c.
 */
#ifndef INSTALL_CORE_H
#define INSTALL_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define INSTALL_BOARD_MAX    32         /* a board id with its NUL */
#define INSTALL_VER_MAX      12         /* "255.255.255" with its NUL */
#define INSTALL_SLEEP_MS     (60 * 60 * 1000)  /* then the mode expires */
#define INSTALL_CHECK_MS     (60 * 1000)       /* between looks for an image */
#define INSTALL_RESCAN_MS    (30 * 60 * 1000)  /* unheard: a new search */
#define INSTALL_REPORT_MS    (60 * 1000)       /* between repeats of `expired` */
#define INSTALL_MAX_ATTEMPTS 2          /* stagings of one version that did not stick */
#define INSTALL_BACKOFF_MAX_MIN 30      /* longest between failing downloads */

/* -- board ids ------------------------------------------------------------- */

/* [A-Za-z0-9._+-], 1 to 31 characters: "v5.0p2+can+kline". */
static inline bool install_board_valid(const char *id, size_t len)
{
	if (len < 1 || len >= INSTALL_BOARD_MAX) {
		return false;
	}
	for (size_t i = 0; i < len; i++) {
		char c = id[i];

		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		      (c >= '0' && c <= '9') || c == '.' || c == '_' ||
		      c == '+' || c == '-')) {
			return false;
		}
	}
	return true;
}

/* -- the reply token: im=<seq>:<board>[:<version>] or im=0 ----------------- */

struct install_token {
	bool     on;
	uint32_t seq;                   /* which request: a new one each time */
	char     board[INSTALL_BOARD_MAX];  /* the board configured on the server */
	char     ver[INSTALL_VER_MAX];      /* published for it, "" if none said */
};

/* Digits and dots, as many as fit.  Its meaning is fota.c's business. */
static inline bool install_ver_valid(const char *v, size_t len)
{
	if (len < 1 || len >= INSTALL_VER_MAX) {
		return false;
	}
	for (size_t i = 0; i < len; i++) {
		if (!((v[i] >= '0' && v[i] <= '9') || v[i] == '.')) {
			return false;
		}
	}
	return true;
}

/* The text after "im=", len bytes of it.  False when it is no form of it. */
static inline bool install_token_parse(const char *s, size_t len,
				       struct install_token *t)
{
	uint64_t seq = 0;
	size_t i = 0;

	if (len == 1 && s[0] == '0') {
		memset(t, 0, sizeof(*t));
		return true;
	}
	while (i < len && s[i] >= '0' && s[i] <= '9' && i < 10) {
		seq = seq * 10 + (uint64_t)(s[i++] - '0');
	}
	if (i == 0 || i >= len || s[i] != ':' || seq == 0 || seq > UINT32_MAX) {
		return false;
	}
	i++;

	size_t blen = 0;

	while (i + blen < len && s[i + blen] != ':') {
		blen++;
	}
	if (!install_board_valid(s + i, blen)) {
		return false;
	}

	size_t vlen = 0;

	if (i + blen < len) {
		vlen = len - i - blen - 1;
		if (!install_ver_valid(s + i + blen + 1, vlen)) {
			return false;
		}
	}
	memset(t, 0, sizeof(*t));
	t->on = true;
	t->seq = (uint32_t)seq;
	memcpy(t->board, s + i, blen);
	if (vlen) {
		memcpy(t->ver, s + i + blen + 1, vlen);
	}
	return true;
}

/* Takes every "im=..." item (at the start or after a comma) out of cmd, so what
 * is left is the rest of the reply.  *t is the first well-formed one; returns
 * whether there was one. */
static inline bool install_take_im(char *cmd, struct install_token *t)
{
	bool found = false;
	char *p = cmd;

	while (*p) {
		char *comma = strchr(p, ',');
		size_t len = comma ? (size_t)(comma - p) : strlen(p);

		if (len >= 3 && strncmp(p, "im=", 3) == 0) {
			if (!found) {
				found = install_token_parse(p + 3, len - 3, t);
			}
			if (comma) {
				memmove(p, comma + 1, strlen(comma + 1) + 1);
				continue;               /* the next item is now at p */
			}
			if (p > cmd) {
				p[-1] = '\0';
			} else {
				*p = '\0';
			}
			break;
		}
		if (!comma) {
			break;
		}
		p = comma + 1;
	}
	return found;
}

/* The token of a whole reply, "1,<interval>,<movement_alarm>[,...]": 1 with *t
 * filled, 0 for a reply without one, -1 for something that is not a reply.
 * Nothing else in the reply is looked at. */
static inline int install_reply_token(const char *resp, struct install_token *t)
{
	const char *p = resp;

	if (strncmp(p, "1,", 2) != 0) {
		return -1;
	}
	for (int commas = 0; commas < 3; commas++) {
		p = strchr(p, ',');
		if (!p) {
			return commas == 2 ? 0 : -1;
		}
		p++;
	}
	while (*p) {
		size_t len = strcspn(p, ",\n");

		if (len >= 3 && strncmp(p, "im=", 3) == 0 &&
		    install_token_parse(p + 3, len - 3, t)) {
			return 1;
		}
		if (p[len] != ',') {
			break;
		}
		p += len + 1;
	}
	return 0;
}

/* -- the stored record ----------------------------------------------------- */

#define INSTALL_REC_MAGIC 0x33534E49u   /* "INS3" */

struct install_rec {
	uint32_t magic;
	uint32_t seq;                   /* the last request taken up */
	uint32_t owner_ver;             /* the image that entered the mode ... */
	uint32_t staged;                /* version this request staged, 0 none */
	uint8_t  active;
	uint8_t  attempts;              /* stagings of `staged` */
	uint8_t  report;                /* `staged` not yet reported as failed */
	uint8_t  swapped;               /* a power-on reset since entering */
	uint8_t  expired;               /* this request ran out its hour ... */
	uint8_t  unsent;                /* ... and that has not been sent */
	uint8_t  alerted;               /* this request's failure alert arrived */
	uint8_t  pad;
	char     owner_board[INSTALL_BOARD_MAX];  /* ... and its board */
	char     target[INSTALL_BOARD_MAX];       /* the configured board */
};

static inline bool install_rec_valid(const struct install_rec *r, size_t len)
{
	return len == sizeof(*r) && r->magic == INSTALL_REC_MAGIC &&
	       r->active <= 1 && r->swapped <= 1 &&
	       memchr(r->owner_board, '\0', sizeof(r->owner_board)) != NULL &&
	       memchr(r->target, '\0', sizeof(r->target)) != NULL;
}

/* A fresh record for entering the mode. */
static inline void install_rec_enter(struct install_rec *r,
				     const struct install_token *t,
				     uint32_t owner_ver, const char *owner_board)
{
	memset(r, 0, sizeof(*r));
	r->magic = INSTALL_REC_MAGIC;
	r->seq = t->seq;
	r->owner_ver = owner_ver;
	r->active = 1;
	strncpy(r->owner_board, owner_board, sizeof(r->owner_board) - 1);
	strncpy(r->target, t->board, sizeof(r->target) - 1);
}

/* Another request, or another configured board, while in the mode.  The image
 * that entered, and whether the carrier has been swapped, stay as they are.
 * True when the record changed. */
static inline bool install_rec_follow(struct install_rec *r,
				      const struct install_token *t)
{
	if (!t->on || (t->seq == r->seq && strcmp(t->board, r->target) == 0)) {
		return false;
	}
	r->seq = t->seq;
	r->staged = 0;
	r->attempts = 0;
	r->report = 0;
	r->alerted = 0;
	memset(r->target, 0, sizeof(r->target));
	strncpy(r->target, t->board, sizeof(r->target) - 1);
	return true;
}

/* An image of `version` has been downloaded and is about to be swapped in. */
static inline void install_rec_staged(struct install_rec *r, uint32_t version)
{
	if (r->staged != version) {
		r->attempts = 0;
	}
	r->staged = version;
	r->attempts++;
	r->report = 1;
}

/* The hour ran out: out of the mode, and the server still to be told. */
static inline void install_rec_expire(struct install_rec *r)
{
	r->active = 0;
	r->expired = 1;
	r->unsent = 1;
}

/* -- what a boot means ----------------------------------------------------- */

enum install_boot {
	INSTALL_BOOT_NORMAL,            /* not in the mode */
	INSTALL_BOOT_HOLD,              /* in it */
	INSTALL_BOOT_INSTALLED,         /* another image than the one that
					 * entered: run it, and leave the mode
					 * once it has come up */
};

/* The image that entered the mode comes back into it, whatever reset it (a
 * reverted update among them).  Any other image was put there by the
 * installation (or over SWD) and runs normally. */
static inline enum install_boot install_boot_decide(const struct install_rec *r,
						    uint32_t running_ver,
						    const char *running_board)
{
	if (r == NULL || !r->active) {
		return INSTALL_BOOT_NORMAL;
	}
	if (r->owner_ver == running_ver &&
	    strcmp(r->owner_board, running_board) == 0) {
		return INSTALL_BOOT_HOLD;
	}
	return INSTALL_BOOT_INSTALLED;
}

/* -- has the carrier been swapped? ----------------------------------------- */

/* Changing the carrier means unplugging the module, so in the mode a power-on
 * (or brown-out) reset is taken to be the swap.  On the nRF91 that is the one
 * reset that leaves no RESETREAS bit: `err` and `cause` are what
 * hwinfo_get_reset_cause() gave, before anything cleared the register. */
static inline bool install_is_por(int err, uint32_t cause)
{
	return err == 0 && cause == 0;
}

/* A boot that came back into the mode.  True when the record changed. */
static inline bool install_note_por(struct install_rec *r, bool por_boot)
{
	if (!por_boot || !r->active || r->swapped) {
		return false;
	}
	r->swapped = 1;
	return true;
}

/* -- requests while running as a tracker ----------------------------------- */

/* A request already taken up (finished, expired or cancelled) is not taken up
 * again, however often the server repeats it.  r is NULL when nothing is
 * stored. */
static inline bool install_idle_enter(const struct install_rec *r,
				      const struct install_token *t)
{
	return t->on && (r == NULL || r->seq != t->seq);
}

/* The server still asks for a request that expired here: it has not heard. */
static inline bool install_idle_expired(const struct install_rec *r,
					const struct install_token *t)
{
	return t->on && r != NULL && r->seq == t->seq && !r->active &&
	       r->expired;
}

/* -- a download that failed ------------------------------------------------ */

/* An image is hundreds of kB and the SIM's data allowance is small, so the
 * same version is not fetched again at once: 1, 2, 4, 8, 16, then every 30
 * minutes.  All zero: nothing has failed. */
struct install_backoff {
	char     ver[INSTALL_VER_MAX];  /* offered by the server when it failed */
	uint8_t  fails;                 /* in a row, counted up to the longest */
	int64_t  next_ms;               /* uptime of the next attempt */
};

static inline void install_backoff_failed(struct install_backoff *b,
					  const char *offered, int64_t now_ms)
{
	if (strcmp(b->ver, offered) != 0) {
		memset(b, 0, sizeof(*b));
		strncpy(b->ver, offered, sizeof(b->ver) - 1);
	}
	if (b->fails < 6) {
		b->fails++;
	}

	int min = 1 << (b->fails - 1);

	if (min > INSTALL_BACKOFF_MAX_MIN) {
		min = INSTALL_BACKOFF_MAX_MIN;
	}
	b->next_ms = now_ms + (int64_t)min * 60 * 1000;
}

/* Whether the version the server offers ("" for none) is one to leave alone for
 * now.  Another version ends the backoff. */
static inline bool install_backoff_waits(struct install_backoff *b,
					 const char *offered, int64_t now_ms)
{
	if (offered[0] == '\0') {
		return false;
	}
	if (strcmp(b->ver, offered) != 0) {
		memset(b, 0, sizeof(*b));
		return false;
	}
	return now_ms < b->next_ms;
}

/* -- which published image counts ------------------------------------------ */

enum install_img {
	INSTALL_IMG_INSTALL,            /* download it */
	INSTALL_IMG_CURRENT,            /* the running image already is it */
	INSTALL_IMG_NONE,               /* nothing for the configured board */
	INSTALL_IMG_BLOCKED,            /* withheld, or it failed to boot here */
};

/* What the version the server named is worth, before asking for its manifest;
 * `available` 0 when it named none.  For another board than the running one any
 * version will do; for the same board only a newer one, and otherwise there is
 * nothing left to install. */
static inline enum install_img install_version_decide(const struct install_rec *r,
						      uint32_t available,
						      const char *running_board,
						      uint32_t running_ver)
{
	if (strcmp(r->target, running_board) == 0 && available <= running_ver) {
		return INSTALL_IMG_CURRENT;
	}
	if (available == 0) {
		return INSTALL_IMG_NONE;
	}
	if (available == r->staged && r->attempts >= INSTALL_MAX_ATTEMPTS) {
		return INSTALL_IMG_BLOCKED;
	}
	return INSTALL_IMG_INSTALL;
}

/* The same for a manifest.  manifest_board is NULL for one that names no board,
 * which in the mode does not count. */
static inline enum install_img install_image_decide(const struct install_rec *r,
						    const char *manifest_board,
						    uint32_t available,
						    const char *running_board,
						    uint32_t running_ver)
{
	if (manifest_board == NULL || strcmp(manifest_board, r->target) != 0) {
		return INSTALL_IMG_NONE;
	}
	return install_version_decide(r, available, running_board, running_ver);
}

#endif
