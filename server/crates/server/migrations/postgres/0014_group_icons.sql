-- Groups have pictures as well, kept with those of channels.
ALTER TABLE user_group ADD COLUMN icon TEXT REFERENCES channel_icon;
