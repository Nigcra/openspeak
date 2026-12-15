-- The channel where users who are away are moved to. At most one.
ALTER TABLE channel ADD COLUMN afk BOOLEAN NOT NULL DEFAULT false;
CREATE UNIQUE INDEX channel_afk ON channel (afk) WHERE afk;

-- Servers so far were created with a channel called AFK, which is now used for this. Not the
-- first channel, where users arrive.
UPDATE channel SET afk = true
WHERE id = (SELECT min(id) FROM channel
            WHERE lower(name) = 'afk' AND id > (SELECT min(id) FROM channel));
