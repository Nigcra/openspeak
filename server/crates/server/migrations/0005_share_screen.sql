-- Sharing the screen. Whoever may speak may share, and whoever may not speak may not share
-- either, which also covers private channels.
INSERT INTO permission_rule (group_id, account_id, channel_id, permission, allow)
SELECT group_id, account_id, channel_id, 'share_screen', allow
FROM permission_rule
WHERE permission = 'speak';
