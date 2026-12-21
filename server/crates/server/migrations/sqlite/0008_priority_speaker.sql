-- Speaking so that the others are turned down, for those who may remove people from the server:
-- at a LAN party, the organizers.
INSERT INTO permission_rule (group_id, account_id, channel_id, permission, allow)
SELECT group_id, account_id, channel_id, 'priority_speaker', allow
FROM permission_rule
WHERE permission = 'kick';
