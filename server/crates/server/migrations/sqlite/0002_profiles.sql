-- Profiles log in with an Ed25519 key, which they prove to hold, instead of a password. Their
-- name is the nickname they used last and need not be unique: name_key is '#' and the key in
-- hexadecimal for them, which no name can be.
ALTER TABLE account ADD COLUMN public_key BLOB;
CREATE UNIQUE INDEX account_public_key ON account (public_key);
ALTER TABLE account ADD COLUMN last_seen INTEGER;

-- Settings of the server itself, such as its id, which clients derive profile keys from.
CREATE TABLE setting (
    name  TEXT PRIMARY KEY,
    value TEXT NOT NULL
);
