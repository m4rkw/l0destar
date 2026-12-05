-- The hardware a device reports (hw=), on its own row.
--
-- The firmware sends the parts it found fitted -- power monitor, IMU, flash,
-- GNSS, IO expander and the modem firmware -- as role:value tokens joined by
-- '/', on the first record after a boot and on settings sync, for example
--   hw=pm:INA238/imu:ASM330LHHX/fl:C22817/gn:MAX-M10S/mfw:2.0.4
-- The server keeps the newest valid one here and records a device event when
-- it changes.  There is no log.hw: it only changes with a part swap or a
-- modem update, so a copy on every log row would only be bulk.
--
-- Nullable, at the end of the row: instant.  ALGORITHM=INSTANT makes the
-- statement fail instead of rebuilding the table should the server not be
-- able to.  Safe to apply before or after the server that writes it.
--   mysql tracker < migrations/2026-12-03_device_hw.sql

ALTER TABLE `device`
  ADD COLUMN `hw` VARCHAR(128) DEFAULT NULL
    COMMENT 'fitted parts the unit last reported (hw=), role:value joined by /; never blanked',
  ALGORITHM=INSTANT;
