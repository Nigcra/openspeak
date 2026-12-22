-- Pictures of channels, each kept once under the SHA-256 of the PNG file in hexadecimal.
CREATE TABLE channel_icon (
    hash TEXT PRIMARY KEY,
    png  BYTEA NOT NULL
);
ALTER TABLE channel ADD COLUMN icon TEXT REFERENCES channel_icon;
