-- The secret of the authenticator app for logins to the web interface, if one is set up.
ALTER TABLE account ADD COLUMN totp_secret BYTEA;
