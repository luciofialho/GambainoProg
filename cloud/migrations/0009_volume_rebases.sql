-- Volume rebases (Povoto/docs/volume-rebase.md): every rebase seen in the batch
-- state lines ("xu", "xa", "xs", "xb", "xf": the last one), for the graph
-- correction. The SG reading and the rebase take turns in the state.
CREATE TABLE volume_rebases (
  povoto_id INTEGER NOT NULL,
  batch INTEGER NOT NULL,
  epoch INTEGER NOT NULL,        -- local epoch of the rebase: rows before it are corrected
  anchor_epoch INTEGER NOT NULL, -- collection of the last SG reading before it (0 = none: the OG)
  anchor_sg REAL NOT NULL,       -- its measured SG
  sg_before REAL NOT NULL,       -- calculated right before the rebase
  sg_after REAL NOT NULL,        -- and right after
  PRIMARY KEY (povoto_id, batch, epoch)
);
