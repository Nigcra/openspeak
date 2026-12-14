# Accounts and permissions

Accounts need a PostgreSQL database (`--database-url`). Without one, everybody is a guest who
may join, speak, write and create temporary channels.

## Who somebody is

- **Guests** choose a nickname and, if the server has one, enter the server password.
- **Accounts** log in with their own password instead. Their nickname is the account's name,
  and nobody else can use it.

Accounts belong to any number of groups. A new database has the groups *Admin* (everything) and
*Moderator* (manage channels, move, kick, ban, read the audit log).

## What can be allowed

| Permission | Per channel | Allows |
|---|---|---|
| `join` | yes | Enter a channel |
| `speak` | yes | Be heard |
| `write` | yes | Write to everyone in a channel. Server-wide it also covers private messages |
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
it is either **server-wide** or for one channel. To decide, the server takes all rules for the
person that are server-wide or for the channel in question:

1. If any of them denies, the answer is no.
2. Otherwise, if any of them allows, the answer is yes.
3. Otherwise the answer is no.

The web interface shows the result for an account together with the rule that decides.

The order of rules does not matter, and neither does how specific they are: **a deny cannot be
overruled.** This keeps the answer to "why can't they do this?" short: look for a deny, then
for a missing allow.

**Private channels** do not need a deny. Turn off `inherit` for the channel, and server-wide
*allow* rules no longer count there; then allow `join`, `speak` and `write` to those who should get in.
Server-wide denies still count. This also applies to admins, who can add a rule for themselves.

Example: members only in a channel, but Bob may not speak anywhere:

| For | Where | Rule |
|---|---|---|
| *(channel with `inherit` off)* | | |
| group Members | the channel | allow `join`, allow `speak`, allow `write` |
| account Bob | server-wide | deny `speak` |

Changes take effect at once. Losing `join` for the channel somebody is in moves them to the
first channel, and losing `speak` silences them in the middle of a sentence. Users who were
moved somewhere by others may stay without having `join`.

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
banned people, but never passwords or their hashes. They are kept until somebody deletes them
from the table `audit_log`.
