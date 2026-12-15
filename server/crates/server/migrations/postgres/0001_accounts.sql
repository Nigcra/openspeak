-- Names are compared by name_key, which the server fills with the lower-case name.
CREATE TABLE account (
    id            INTEGER GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    name          TEXT NOT NULL,
    name_key      TEXT NOT NULL UNIQUE,
    password_hash TEXT NOT NULL,
    -- Goes up with every new password, which ends logins made with older ones.
    password_version INTEGER NOT NULL DEFAULT 1,
    disabled      BOOLEAN NOT NULL DEFAULT false,
    created_at    TIMESTAMPTZ NOT NULL DEFAULT now()
);

CREATE TABLE user_group (
    id       INTEGER GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    name     TEXT NOT NULL,
    name_key TEXT NOT NULL UNIQUE
);

CREATE TABLE membership (
    account_id INTEGER NOT NULL REFERENCES account ON DELETE CASCADE,
    group_id   INTEGER NOT NULL REFERENCES user_group ON DELETE CASCADE,
    PRIMARY KEY (account_id, group_id)
);

CREATE TABLE channel (
    id      INTEGER GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    name    TEXT NOT NULL,
    -- Whether server-wide allow rules count in this channel. Deny rules always do.
    inherit BOOLEAN NOT NULL DEFAULT true
);

-- Without group and account, a rule is for everyone. Without channel, it is server-wide.
CREATE TABLE permission_rule (
    group_id   INTEGER REFERENCES user_group ON DELETE CASCADE,
    account_id INTEGER REFERENCES account ON DELETE CASCADE,
    channel_id INTEGER REFERENCES channel ON DELETE CASCADE,
    permission TEXT NOT NULL,
    allow      BOOLEAN NOT NULL,
    CHECK (group_id IS NULL OR account_id IS NULL),
    UNIQUE NULLS NOT DISTINCT (group_id, account_id, channel_id, permission)
);

CREATE TABLE ban (
    id         INTEGER GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    -- What the banned person was called, for display.
    name       TEXT NOT NULL,
    account_id INTEGER REFERENCES account ON DELETE CASCADE,
    ip         TEXT,
    reason     TEXT NOT NULL,
    created_at TIMESTAMPTZ NOT NULL DEFAULT now(),
    expires_at TIMESTAMPTZ,
    CHECK (account_id IS NOT NULL OR ip IS NOT NULL)
);

-- Holds names as text and no references, so that entries outlive what they are about.
CREATE TABLE audit_log (
    id       BIGINT GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    at       TIMESTAMPTZ NOT NULL DEFAULT now(),
    actor_id INTEGER,
    actor    TEXT NOT NULL,
    action   TEXT NOT NULL,
    target   TEXT NOT NULL,
    details  JSONB NOT NULL
);

INSERT INTO user_group (name, name_key) VALUES ('Admin', 'admin'), ('Moderator', 'moderator');

INSERT INTO permission_rule (group_id, permission, allow)
SELECT user_group.id, permission, true
FROM user_group, unnest(ARRAY[
    'join', 'speak', 'create_temporary_channels', 'manage_channels', 'move_users', 'kick',
    'ban', 'manage_accounts', 'manage_permissions', 'view_audit_log'
]) AS permission
WHERE user_group.name_key = 'admin';

INSERT INTO permission_rule (group_id, permission, allow)
SELECT user_group.id, permission, true
FROM user_group, unnest(ARRAY[
    'manage_channels', 'move_users', 'kick', 'ban', 'view_audit_log'
]) AS permission
WHERE user_group.name_key = 'moderator';

INSERT INTO permission_rule (permission, allow)
VALUES ('join', true), ('speak', true), ('create_temporary_channels', true);
