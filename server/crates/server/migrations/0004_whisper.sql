-- Whispering. Whoever may speak may whisper, and whoever may not speak may not whisper either,
-- which also covers private channels.
INSERT INTO permission_rule (group_id, account_id, channel_id, permission, allow)
SELECT group_id, account_id, channel_id, 'whisper', allow
FROM permission_rule
WHERE permission = 'speak';
