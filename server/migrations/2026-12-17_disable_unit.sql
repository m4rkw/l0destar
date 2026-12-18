-- Disable unit (firmware du=, F,off): shut the unit down until it is reset.
-- While set, replies carry du=1; the unit's F,off clears it.  Apply once
-- (safe to repeat):
--   mysql tracker < migrations/2026-12-17_disable_unit.sql

ALTER TABLE `device`
  ADD COLUMN IF NOT EXISTS `disable_unit` TINYINT(1) NOT NULL DEFAULT 0;
