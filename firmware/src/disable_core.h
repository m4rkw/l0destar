/*
 * "Disable unit", the pure parts (checked on the host: tests/test_disable.py).
 * The server's reply carries du=1; the unit says F,off and shuts down until it
 * is reset (main.c).
 */
#ifndef DISABLE_CORE_H
#define DISABLE_CORE_H

#include <stdbool.h>
#include <string.h>

#define DISABLE_CONFIRM_LINE  "F,off"
#define DISABLE_CONFIRM_TRIES 4

/* Takes every "du=..." item out of cmd (comma separated), so that it is never
 * run as a command.  True only for an item that is exactly "du=1". */
static inline bool disable_take_du(char *cmd)
{
	bool found = false;
	char *p = cmd;

	while (*p) {
		char *comma = strchr(p, ',');
		size_t len = comma ? (size_t)(comma - p) : strlen(p);

		if (len >= 3 && strncmp(p, "du=", 3) == 0) {
			found = found || (len == 4 && p[3] == '1');
			if (comma) {
				memmove(p, comma + 1, strlen(comma + 1) + 1);
				continue;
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

/* Sends the confirmation until one is answered, DISABLE_CONFIRM_TRIES at most.
 * The unit shuts down either way. */
static inline bool disable_confirm(bool (*exchange)(const char *line))
{
	for (int i = 0; i < DISABLE_CONFIRM_TRIES; i++) {
		if (exchange(DISABLE_CONFIRM_LINE)) {
			return true;
		}
	}
	return false;
}

#endif
