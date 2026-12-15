-- Offering files to others. Whoever may write may send files, and whoever may not write may not
-- send files either, which also covers private channels.
INSERT INTO permission_rule (group_id, account_id, channel_id, permission, allow)
SELECT group_id, account_id, channel_id, 'send_files', allow
FROM permission_rule
WHERE permission = 'write';
