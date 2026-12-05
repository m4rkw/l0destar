/*
 * The hw= telemetry field: the parts the board carries, as role:value tokens
 * joined by '/', in a fixed order (pm imu fl gn io mfw), e.g.
 *   pm:INA238/imu:ASM330LHHX/fl:C22817/gn:MAX-M10S/mfw:2.0.4
 * Values are [A-Za-z0-9._+-] only; the whole string is at most HWI_MAX chars.
 * Pure C with no Zephyr includes, so it is checked on the host:
 * tests/test_hw_ident.py.  Where the values come from is hw_ident.c.
 */
#ifndef HW_IDENT_CORE_H
#define HW_IDENT_CORE_H

#include <stddef.h>
#include <string.h>

#define HWI_MAX 120

static inline int hwi_char_ok(char c)
{
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
	       (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '+' ||
	       c == '-';
}

/* Appends "<role>:<value>" to the string in buf (len chars so far), with a
 * '/' first if it is not the first.  Anything outside the allowed set becomes
 * '-'.  A NULL or empty value is a part that is not known (yet) and adds
 * nothing; so does a token that would take the string past HWI_MAX or past
 * size.  Returns the new length. */
static inline size_t hwi_add(char *buf, size_t size, size_t len,
			     const char *role, const char *value)
{
	size_t rl = strlen(role);
	size_t vl = value ? strlen(value) : 0;
	size_t need = (len ? 1 : 0) + rl + 1 + vl;

	if (vl == 0 || len + need > HWI_MAX || len + need >= size) {
		return len;
	}
	if (len) {
		buf[len++] = '/';
	}
	memcpy(&buf[len], role, rl);
	len += rl;
	buf[len++] = ':';
	for (size_t i = 0; i < vl; i++) {
		buf[len++] = hwi_char_ok(value[i]) ? value[i] : '-';
	}
	buf[len] = '\0';
	return len;
}

/* The version number out of an AT%SHORTSWVER reply ("%SHORTSWVER: <name>_2.0.4",
 * then CR/LF and OK): what follows the last '_' of the first line, or the whole
 * line if it has none or what follows does not start with a digit.  Writes
 * nothing and returns 0 if there is no such line. */
static inline size_t hwi_modem_fw(const char *resp, char *out, size_t size)
{
	const char *p = strchr(resp, ':');
	const char *e, *us;
	size_t n;

	if (!p || size < 2) {
		return 0;
	}
	for (p++; *p == ' '; p++) {
	}
	for (e = p; *e && *e != '\r' && *e != '\n'; e++) {
	}
	us = NULL;
	for (const char *q = p; q < e; q++) {
		if (*q == '_') {
			us = q;
		}
	}
	if (us && us + 1 < e && us[1] >= '0' && us[1] <= '9') {
		p = us + 1;
	}
	n = (size_t)(e - p);
	if (n == 0) {
		return 0;
	}
	if (n > size - 1) {
		n = size - 1;
	}
	memcpy(out, p, n);
	out[n] = '\0';
	return n;
}

#endif
