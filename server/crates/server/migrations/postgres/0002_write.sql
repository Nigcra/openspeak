-- Text messages. Whoever may speak may write, and whoever may not speak may not write either,
-- which also covers private channels.
INSERT INTO permission_rule (group_id, account_id, channel_id, permission, allow)
SELECT group_id, account_id, channel_id, 'write', allow
FROM permission_rule
WHERE permission = 'speak';
