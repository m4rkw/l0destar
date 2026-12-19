/*
 * What the board carries, for the hw= telemetry field (hw_ident_core.h).  Each
 * part's identity is the one its own driver already read at boot; nothing here
 * touches a bus.  A part the board profile does not have gets no token; one it
 * has that did not answer is "none"; one whose answer is not in yet (the GNSS
 * receiver's version reply, the flash behind a CAN rail that is still down) is
 * left out until it is, and data.c sends the string again when it changes.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "hw_ident_core.h"

#ifdef CONFIG_APP_BOARD_HAS_EXT_FLASH
#include "extflash.h"
#endif
#ifdef CONFIG_APP_BOARD_HAS_IO_EXPANDER
#include "io_exp.h"
#endif

static char s_mfw[24];

void hw_ident_set_modem_fw(const char *fw)
{
	snprintf(s_mfw, sizeof(s_mfw), "%s", fw);
}

#ifdef CONFIG_APP_BOARD_HAS_EXT_FLASH
static const char *flash_part(char *buf, size_t size)
{
	uint8_t id[3];

	if (extflash_boot_check(id) == -EAGAIN) {
		return NULL;
	}
	if ((id[0] == 0xFF && id[1] == 0xFF && id[2] == 0xFF) ||
	    (id[0] == 0x00 && id[1] == 0x00 && id[2] == 0x00)) {
		return "none";
	}
	snprintf(buf, size, "%02X%02X%02X", id[0], id[1], id[2]);
	return buf;
}
#endif

size_t hw_ident_string(char *buf, size_t size)
{
	size_t len = 0;

	if (size == 0) {
		return 0;
	}
	buf[0] = '\0';
	len = hwi_add(buf, size, len, "pm", hw_power_part());
	len = hwi_add(buf, size, len, "imu", accel_part());
#ifdef CONFIG_APP_BOARD_HAS_EXT_FLASH
	{
		char id[8];

		len = hwi_add(buf, size, len, "fl", flash_part(id, sizeof(id)));
	}
#else
	/* Not fitted: '-' clears what the server kept from another profile. */
	len = hwi_add(buf, size, len, "fl", "-");
#endif
	len = hwi_add(buf, size, len, "gn", gnss_hw_part());
#ifdef CONFIG_APP_BOARD_HAS_IO_EXPANDER
	len = hwi_add(buf, size, len, "io", io_exp_ok() ? "TCA6408A" : "none");
#else
	len = hwi_add(buf, size, len, "io", "-");
#endif
	len = hwi_add(buf, size, len, "mfw", s_mfw);
	return len;
}
