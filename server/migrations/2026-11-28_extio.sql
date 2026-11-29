-- The low-side outputs of a v5.0p2 board as runtime tunables: extio1 (xe1)
-- and extio2 (xe2), 0 or 1 (on).  NULL = off.  Apply once (safe to repeat),
-- before the server code that writes them:
--   mysql tracker < migrations/2026-11-28_extio.sql

ALTER TABLE `device`
  ADD COLUMN IF NOT EXISTS `extio1` TINYINT DEFAULT NULL,
  ADD COLUMN IF NOT EXISTS `extio2` TINYINT DEFAULT NULL;
