-- Muting others, which moderators who may kick may do as well, and the settings of the server,
-- for those who may manage permissions on the whole server.
INSERT INTO permission_rule (group_id, account_id, channel_id, permission, allow)
SELECT group_id, account_id, channel_id, 'mute_users', allow
FROM permission_rule
WHERE permission = 'kick';

INSERT INTO permission_rule (group_id, account_id, channel_id, permission, allow)
SELECT group_id, account_id, channel_id, 'manage_server', allow
FROM permission_rule
WHERE permission = 'manage_permissions' AND channel_id IS NULL;
