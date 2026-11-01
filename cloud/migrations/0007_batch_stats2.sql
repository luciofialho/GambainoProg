-- Dashboard statistics, two pages (Povoto/docs/web-dashboard.md): added
-- volume, dumps, additions, total and added ABV from the batch state line
-- ("av", "dc", "ac", "ab", "aa"). NULL = firmware that does not send them.
ALTER TABLE batches ADD COLUMN added_volume REAL;      -- L
ALTER TABLE batches ADD COLUMN dump_count INTEGER;
ALTER TABLE batches ADD COLUMN addition_count INTEGER;
ALTER TABLE batches ADD COLUMN abv_total REAL;         -- %
ALTER TABLE batches ADD COLUMN abv_added REAL;         -- %
