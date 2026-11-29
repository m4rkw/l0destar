/* The two low-side outputs; see extio.h. */

#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>

#include "extio.h"
#include "hw_common.h"
#include "pins.h"

LOG_MODULE_REGISTER(extio, CONFIG_APP_LOG_LEVEL);

void extio_set(int output, bool on)
{
	int pin = output == 1 ? PIN_EXTIO1 : output == 2 ? PIN_EXTIO2 : -1;

	if (pin < 0) {
		return;
	}

	int err = gpio_pin_configure(hw_gpio0, pin,
				     on ? GPIO_OUTPUT_HIGH : GPIO_OUTPUT_LOW);

	if (err) {
		LOG_WRN("EXTIO%d: P0.%d not set (%d)", output, pin, err);
	}
}

void extio_init(void)
{
	extio_set(1, false);
	extio_set(2, false);
}
