-- Channels inside channels. Top level if missing. The server makes sure there are no loops.
ALTER TABLE channel
    ADD COLUMN parent_id INTEGER REFERENCES channel ON DELETE CASCADE CHECK (parent_id <> id);
COMMENT ON COLUMN channel.inherit IS
    'Whether allow rules from further up count here: those of the parent, or server-wide ones.';
