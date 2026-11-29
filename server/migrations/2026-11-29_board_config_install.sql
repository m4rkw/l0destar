-- Installation mode, replaced: the board configured for a unit and the state of
-- changing it.  Drops the old mode's report columns.  Apply once (safe to
-- repeat), before the server code that reads the new columns, and not while
-- the old code still runs if it writes install_report / install_enable:
--   mysql tracker < migrations/2026-11-29_board_config_install.sql

ALTER TABLE `device`
  ADD COLUMN IF NOT EXISTS `board_config` VARCHAR(32) DEFAULT NULL,
  ADD COLUMN IF NOT EXISTS `install_mode` TINYINT(1) NOT NULL DEFAULT 0,
  ADD COLUMN IF NOT EXISTS `install_seq` INT UNSIGNED DEFAULT NULL,
  ADD COLUMN IF NOT EXISTS `install_status` VARCHAR(12) DEFAULT NULL,
  ADD COLUMN IF NOT EXISTS `install_status_at` DATETIME DEFAULT NULL,
  ADD COLUMN IF NOT EXISTS `install_ack_at` DATETIME DEFAULT NULL,
  ADD COLUMN IF NOT EXISTS `fota_inhibit` TINYINT(1) DEFAULT NULL,
  DROP COLUMN IF EXISTS `install_report`,
  DROP COLUMN IF EXISTS `install_enable`;

-- A unit left in the old mode is not put into the new one: that has a request
-- number, which the old mode never set.
UPDATE `device` SET `install_mode` = 0
  WHERE `install_mode` = 1 AND `install_seq` IS NULL;
