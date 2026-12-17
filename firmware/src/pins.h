#ifndef PINS_H_
#define PINS_H_

/* PCB pin assignments — P0.x GPIO numbers, -1 = not fitted on this board.
 *
 * All values come from Kconfig (APP_PIN_*).  The per-board defaults live in
 * Kconfig.boards, selected by the APP_BOARD choice; a bench or board variant
 * can still remap any signal from local.conf without touching code. */
#define PIN_K1_TX      CONFIG_APP_PIN_K1_TX
#define PIN_K1_RX      CONFIG_APP_PIN_K1_RX
#define PIN_K2_TX      CONFIG_APP_PIN_K2_TX
#define PIN_K2_RX      CONFIG_APP_PIN_K2_RX
#define PIN_L_SEND     CONFIG_APP_PIN_L_SEND
#define PIN_L_RECV     CONFIG_APP_PIN_L_RECV
#define PIN_L_SENSE    CONFIG_APP_PIN_L_SENSE
#define PIN_K_EN       CONFIG_APP_PIN_K_EN
#define PIN_K_SLEEP    CONFIG_APP_PIN_K_SLEEP
#define PIN_AUX_SW     CONFIG_APP_PIN_AUX_SW
#define PIN_OBD_EN     CONFIG_APP_PIN_OBD_EN
#define PIN_CAN_EN     CONFIG_APP_PIN_CAN_EN
#define PIN_TWI_SDA    CONFIG_APP_PIN_TWI_SDA
#define PIN_TWI_SCL    CONFIG_APP_PIN_TWI_SCL
#define PIN_INA_ALRT   CONFIG_APP_PIN_INA_ALRT
#define PIN_ACC_INT1   CONFIG_APP_PIN_ACC_INT1
#define PIN_ACC_INT2   CONFIG_APP_PIN_ACC_INT2
#define PIN_IGN_SENSE  CONFIG_APP_PIN_IGN_SENSE

/* MCP2518FD CAN controller (SPI bit-banged; -1 on boards without CAN) */
#define PIN_CAN_SCK    CONFIG_APP_PIN_CAN_SCK
#define PIN_CAN_SDI    CONFIG_APP_PIN_CAN_SDI
#define PIN_CAN_SDO    CONFIG_APP_PIN_CAN_SDO
#define PIN_CAN_CS     CONFIG_APP_PIN_CAN_CS
#define PIN_CAN_INT    CONFIG_APP_PIN_CAN_INT

/* Status LEDs (-1 = not fitted; LED4/5 exist only on v2.1 mini) */
#define PIN_LED1       CONFIG_APP_PIN_LED1
#define PIN_LED2       CONFIG_APP_PIN_LED2
#define PIN_LED3       CONFIG_APP_PIN_LED3
#define PIN_LED4       CONFIG_APP_PIN_LED4
#define PIN_LED5       CONFIG_APP_PIN_LED5

/* Switched-rail status sense inputs (v3.1+).  The 3.3V senses read high
 * while their rail is up; the 12V sense is inverted by a 2N7002 and reads
 * low while PP12V_K is up (CONFIG_APP_BOARD_RAIL_ST_12V_ACTIVE_LOW). */
/* v5.0p3 has no expander: its senses are nRF pins again, the receiver's
 * backup supply (APP_PIN_BCKP_RAIL_ST) among them. */
/* On v5.0p2 they are ports of the I2C expander, with one more on the
 * receiver's backup supply, so these are "senses" and not necessarily nRF pins:
 * read them with hw_rail_sense_get(), never as a GPIO (io_exp_core.h). */
#ifdef CONFIG_APP_BOARD_HAS_IO_EXPANDER
#include "io_exp_core.h"
#define PIN_GPS_RAIL_ST    IO_EXP_SENSE(IO_EXP_GNSS_ST)
#define PIN_CAN_RAIL_ST    IO_EXP_SENSE(IO_EXP_CAN_ST)
#define PIN_K3V3_RAIL_ST   IO_EXP_SENSE(IO_EXP_K3V3_ST)
#define PIN_K12V_RAIL_ST   IO_EXP_SENSE(IO_EXP_K12V_ST)
#define PIN_BCKP_RAIL_ST   IO_EXP_SENSE(IO_EXP_BCKP_ST)
#else
#define PIN_GPS_RAIL_ST    CONFIG_APP_PIN_GPS_RAIL_ST
#define PIN_CAN_RAIL_ST    CONFIG_APP_PIN_CAN_RAIL_ST
#define PIN_K3V3_RAIL_ST   CONFIG_APP_PIN_K3V3_RAIL_ST
#define PIN_K12V_RAIL_ST   CONFIG_APP_PIN_K12V_RAIL_ST
#define PIN_BCKP_RAIL_ST   CONFIG_APP_PIN_BCKP_RAIL_ST
#endif

/* v5.0p2: the expander's interrupt, the backup boost's enable signal and the
 * two low-side outputs.  The symbols exist only where the part does. */
#ifdef CONFIG_APP_PIN_EXP_INT
#define PIN_EXP_INT        CONFIG_APP_PIN_EXP_INT
#else
#define PIN_EXP_INT        (-1)
#endif
#ifdef CONFIG_APP_PIN_BACKUP_PWR
#define PIN_BACKUP_PWR     CONFIG_APP_PIN_BACKUP_PWR
#else
#define PIN_BACKUP_PWR     (-1)
#endif
#ifdef CONFIG_APP_PIN_EXTIO1
#define PIN_EXTIO1         CONFIG_APP_PIN_EXTIO1
#define PIN_EXTIO2         CONFIG_APP_PIN_EXTIO2
#else
#define PIN_EXTIO1         (-1)
#define PIN_EXTIO2         (-1)
#endif

/* The AUX domain's rail, as the schematic names it: the GPS antenna bias on
 * boards with the built-in receiver, the whole external receiver on v4.0. */
#ifdef CONFIG_APP_BOARD_HAS_EXT_GNSS
#define GPS_RAIL_NAME  "PP3V3_GNSS"
#else
#define GPS_RAIL_NAME  "PP3V3_GPS"
#endif

/* External GNSS receiver (v4.0): the UART to the MAX-M10S, its 1PPS output
 * and the switch for its backup supply.  -1 where there is none. */
#define PIN_GNSS_TX        CONFIG_APP_PIN_GNSS_TX
#define PIN_GNSS_RX        CONFIG_APP_PIN_GNSS_RX
#define PIN_GNSS_TIMEPULSE CONFIG_APP_PIN_GNSS_TIMEPULSE
#define PIN_GNSS_BCKP_EN   CONFIG_APP_PIN_GNSS_BCKP_EN

/* External SPI NOR flash (MX25R6435F, src/extflash.c), bit-banged.  -1 where
 * there is none.  Named as the flash sees them, like the CAN controller's:
 * SDI is data into the flash.  On the v4.1.x designs they are the CAN
 * controller's bus pins, and only FLASH_CS is its own. */
#define PIN_FLASH_SCK  CONFIG_APP_PIN_FLASH_SCK
#define PIN_FLASH_SDI  CONFIG_APP_PIN_FLASH_SDI
#define PIN_FLASH_SDO  CONFIG_APP_PIN_FLASH_SDO
#define PIN_FLASH_CS   CONFIG_APP_PIN_FLASH_CS

/* 0-30V AIO inputs (v2.1 only) */
#define PIN_AIO1       CONFIG_APP_PIN_AIO1
#define PIN_AIO2       CONFIG_APP_PIN_AIO2
#define PIN_AIO3       CONFIG_APP_PIN_AIO3
#define PIN_AIO4       CONFIG_APP_PIN_AIO4
#define PIN_AIO5       CONFIG_APP_PIN_AIO5
#define PIN_AIO6       CONFIG_APP_PIN_AIO6

/* INA and accelerometer share the TWIM bus */
#define PIN_INA_SDA    PIN_TWI_SDA
#define PIN_INA_SCL    PIN_TWI_SCL
#define PIN_ACC_SDA    PIN_TWI_SDA
#define PIN_ACC_SCL    PIN_TWI_SCL

#endif
