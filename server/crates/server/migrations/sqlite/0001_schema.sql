-- The same tables as in PostgreSQL after all of its migrations. Times are seconds since 1970.
-- AUTOINCREMENT, so that the id of something deleted is never given to something new.

-- Names are compared by name_key, which the server fills with the lower-case name.
CREATE TABLE account (
    id            INTEGER PRIMARY KEY AUTOINCREMENT,
    name          TEXT NOT NULL,
    name_key      TEXT NOT NULL UNIQUE,
    password_hash TEXT NOT NULL,
    -- Goes up with every new password, which ends logins made with older ones.
    password_version INTEGER NOT NULL DEFAULT 1,
    disabled      BOOLEAN NOT NULL DEFAULT false,
    created_at    INTEGER NOT NULL DEFAULT (unixepoch()),
    -- Bots log in with a key instead of a password. Only its SHA-256 is kept. Their password
    -- hash is unusable.
    bot           BOOLEAN NOT NULL DEFAULT false,
    key_hash      BLOB UNIQUE,
    CHECK (bot = (key_hash IS NOT NULL))
);

CREATE TABLE user_group (
    id       INTEGER PRIMARY KEY AUTOINCREMENT,
    name     TEXT NOT NULL,
    name_key TEXT NOT NULL UNIQUE
);

CREATE TABLE membership (
    account_id INTEGER NOT NULL REFERENCES account ON DELETE CASCADE,
    group_id   INTEGER NOT NULL REFERENCES user_group ON DELETE CASCADE,
    PRIMARY KEY (account_id, group_id)
);

CREATE TABLE channel (
    id        INTEGER PRIMARY KEY AUTOINCREMENT,
    name      TEXT NOT NULL,
    -- Whether allow rules from further up count here: those of the parent, or server-wide ones.
    -- Deny rules always do.
    inherit   BOOLEAN NOT NULL DEFAULT true,
    -- Top level if missing. The server makes sure there are no loops.
    parent_id INTEGER REFERENCES channel ON DELETE CASCADE CHECK (parent_id <> id),
    -- The channel where users who are away are moved to. At most one.
    afk       BOOLEAN NOT NULL DEFAULT false
);
CREATE UNIQUE INDEX channel_afk ON channel (afk) WHERE afk;

-- Without group and account, a rule is for everyone. Without channel, it is server-wide.
CREATE TABLE permission_rule (
    group_id   INTEGER REFERENCES user_group ON DELETE CASCADE,
    account_id INTEGER REFERENCES account ON DELETE CASCADE,
    channel_id INTEGER REFERENCES channel ON DELETE CASCADE,
    permission TEXT NOT NULL,
    allow      BOOLEAN NOT NULL,
    CHECK (group_id IS NULL OR account_id IS NULL)
);
-- One rule for each combination, where missing counts as a value of its own. Ids start at 1.
CREATE UNIQUE INDEX permission_rule_once ON permission_rule
    (ifnull(group_id, 0), ifnull(account_id, 0), ifnull(channel_id, 0), permission);

CREATE TABLE ban (
    id         INTEGER PRIMARY KEY AUTOINCREMENT,
    -- What the banned person was called, for display.
    name       TEXT NOT NULL,
    account_id INTEGER REFERENCES account ON DELETE CASCADE,
    ip         TEXT,
    reason     TEXT NOT NULL,
    created_at INTEGER NOT NULL DEFAULT (unixepoch()),
    expires_at INTEGER,
    CHECK (account_id IS NOT NULL OR ip IS NOT NULL)
);

-- Holds names as text and no references, so that entries outlive what they are about.
CREATE TABLE audit_log (
    id       INTEGER PRIMARY KEY AUTOINCREMENT,
    at       INTEGER NOT NULL DEFAULT (unixepoch()),
    actor_id INTEGER,
    actor    TEXT NOT NULL,
    action   TEXT NOT NULL,
    target   TEXT NOT NULL,
    details  TEXT NOT NULL
);

INSERT INTO user_group (name, name_key) VALUES ('Admin', 'admin'), ('Moderator', 'moderator');

INSERT INTO permission_rule (group_id, permission, allow)
SELECT user_group.id, permission.value, true
FROM user_group, json_each('["join", "speak", "write", "whisper", "share_screen", "send_files",
    "create_temporary_channels", "manage_channels", "move_users", "kick", "ban",
    "manage_accounts", "manage_permissions", "view_audit_log"]') AS permission
WHERE user_group.name_key = 'admin';

INSERT INTO permission_rule (group_id, permission, allow)
SELECT user_group.id, permission.value, true
FROM user_group, json_each('["manage_channels", "move_users", "kick", "ban", "view_audit_log"]')
    AS permission
WHERE user_group.name_key = 'moderator';

INSERT INTO permission_rule (permission, allow)
VALUES ('join', true), ('speak', true), ('write', true), ('whisper', true),
    ('share_screen', true), ('send_files', true), ('create_temporary_channels', true);
