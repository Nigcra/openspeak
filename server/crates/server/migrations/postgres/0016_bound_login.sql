-- Profiles that have proven which server they see when logging in. From then on they have to.
ALTER TABLE account ADD COLUMN bound_login BOOLEAN NOT NULL DEFAULT FALSE;
