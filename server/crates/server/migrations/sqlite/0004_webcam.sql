-- Showing one's webcam, allowed wherever sharing the screen is.
INSERT INTO permission_rule (group_id, account_id, channel_id, permission, allow)
SELECT group_id, account_id, channel_id, 'webcam', allow
FROM permission_rule
WHERE permission = 'share_screen';
