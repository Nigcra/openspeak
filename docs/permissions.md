# Accounts and permissions

Accounts are kept in the server's database, an SQLite file or PostgreSQL (`--database-url`). The
first start creates the account `admin` in the group *Admin* with a random password, shown once in
the console. With `--no-database`, everybody is a guest who may join, speak, whisper, write, send
files, share their screen and create temporary channels.

## Who somebody is

- **Guests** choose a nickname and, if the server has one, enter the server password.
- **Accounts** log in with their own password instead. Their nickname is the account's name,
  and nobody else can use it.
- **Bots** are accounts that log in with a key instead of a password, see [bots.md](bots.md).
  Groups and rules apply to them as to everybody else; give a bot only what it needs.

Accounts belong to any number of groups. A new database has the groups *Admin* (everything) and
*Moderator* (manage channels, move, kick, ban, read the audit log).

## What can be allowed

| Permission | Per channel | Allows |
|---|---|---|
| `join` | yes | Enter a channel |
| `speak` | yes | Be heard in the channel one is in |
| `whisper` | yes | Whisper to everyone in a channel. Server-wide it also covers single people |
| `write` | yes | Write to everyone in a channel. Server-wide it also covers private messages |
| `share_screen` | yes | Show the own screen to those in the same channel who want to see it |
| `send_files` | yes | Offer files to the own channel. Server-wide it also covers single people |
| `manage_channels` | yes | Create, rename and delete channels |
| `move_users` | yes | Move others; needed in both channels |
| `create_temporary_channels` | | Create channels that disappear when empty |
| `kick` | | End somebody's connection |
| `ban` | | Keep somebody out, and lift bans |
| `manage_accounts` | | Create, disable and delete accounts, reset passwords |
| `manage_permissions` | | Groups, memberships, rules. Includes the ability to get any right |
| `view_audit_log` | | Read the audit log |

## How rules are combined

A rule allows or denies one permission. It is **for** everyone, a group or a single account, and
it is either **server-wide** or for one channel and its subchannels. To decide, the server takes
all rules for the person that are server-wide, for the channel in question or for one around it:

1. If any of them denies, the answer is no.
2. Otherwise, if any of them allows, the answer is yes.
3. Otherwise the answer is no.

The web interface shows the result for an account together with the rule that decides.

The order of rules does not matter, and neither does how specific they are: **a deny cannot be
overruled.** This keeps the answer to "why can't they do this?" short: look for a deny, then
for a missing allow.

**Private channels** do not need a deny. Turn off `inherit` for the channel, and server-wide
*allow* rules no longer count there; then allow `join`, `speak`,
`whisper`, `write`, `share_screen` and `send_files` to those who should get in.
Denies still count. This also applies to admins, who can add a rule for themselves.

**Subchannels** have the permissions of the channel around them, and rules of their own in
addition. Whoever may join a private channel may therefore join what is in it, and a deny for a
channel counts in all of its subchannels. A subchannel can be private itself: then nothing that is
allowed further up counts in it. Temporary channels have no rules of their own.

- Creating a channel inside another one needs `manage_channels` there, for a temporary one
  `create_temporary_channels` and `join`.
- Deleting a channel deletes its subchannels and needs `manage_channels` in all of them.
- Moving a channel changes who can get in, and therefore needs `manage_permissions`.
- Channels can be 5 levels deep. The first channel, where users arrive, stays on the top level.

Example: members only in a channel, but Bob may not speak anywhere:

| For | Where | Rule |
|---|---|---|
| *(channel with `inherit` off)* | | |
| group Members | the channel | allow `join`, allow `speak`, allow `write` |
| account Bob | server-wide | deny `speak`, deny `whisper` |

`speak` and `whisper` are separate: somebody who may not speak in a channel can still whisper from
there. To silence somebody completely, deny both. When whispering was added, existing rules for
`speak` were copied to `whisper`, and later to `share_screen` in the same way. Rules for `write`
were copied to `send_files` when files were added. Watching a screen needs
no permission of its own: whoever is in the channel may.

Changes take effect at once. Losing `join` for the channel somebody is in moves them to the
first channel, losing `speak` silences them in the middle of a sentence, and
losing `share_screen` ends what they are sharing. Users who were
moved somewhere by others may stay without having `join`. That includes the AFK channel, where
the server moves people who are away; it moves them back only if they may still join their
previous channel.

## Protection against taking over

- Kicking, banning, disabling or deleting somebody needs every server-wide permission that
  person has. Resetting a password needs their permissions in all channels as well.
- Creating an account in a group needs `manage_permissions`, not only `manage_accounts`.
- A change after which nobody could manage permissions any more is refused.
- Whoever has access to the server machine can always repair things with
  `openspeak-server account`.

## Bans

Banning an account keeps it out, and stops the person from coming back as a guest from the same
address. Banning a guest bans the address. Address bans apply to guests only, so that others in
the same household can still use their accounts. For IPv6 the first 64 bits count.

Behind a reverse proxy, set `--trusted-proxy`. Otherwise all guests seem to share the address of
the proxy, and banning one bans them all.

## Audit log

Every change to accounts, groups, rules, channels and bans is recorded in the same transaction
that makes it, together with who did it: if it cannot be recorded, it does not happen. Kicks are
recorded as well, temporary channels and moving users are not. Entries contain the addresses of
banned people, but never passwords, bot keys or their hashes. They are kept until somebody deletes them
from the table `audit_log`.
