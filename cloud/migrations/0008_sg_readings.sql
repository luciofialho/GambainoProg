-- SG readings (Povoto/docs/sg-readings.md): the CO2 adjustment of the batch
-- (mol, "ma" of the batch state) for the statistics, and every reading seen in
-- the state lines ("gu", "gm", "gb": the last one), for the graph correction
-- and the points on Attenuation. NULL = firmware that does not send them.
ALTER TABLE batches ADD COLUMN co2_adjust REAL;        -- mol

CREATE TABLE sg_readings (
  povoto_id INTEGER NOT NULL,
  batch INTEGER NOT NULL,
  epoch INTEGER NOT NULL,       -- local epoch of the reading
  sg REAL NOT NULL,             -- measured
  sg_before REAL NOT NULL,      -- calculated just before the reading
  PRIMARY KEY (povoto_id, batch, epoch)
);
