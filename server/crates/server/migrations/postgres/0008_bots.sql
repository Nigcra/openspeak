-- Bots log in with a key instead of a password. Only its SHA-256 is kept: the key is random and
-- long, so nothing slower is needed. Their password hash is unusable.
ALTER TABLE account ADD COLUMN bot BOOLEAN NOT NULL DEFAULT false;
ALTER TABLE account ADD COLUMN key_hash BYTEA UNIQUE;
ALTER TABLE account ADD CONSTRAINT bots_have_keys CHECK (bot = (key_hash IS NOT NULL));
