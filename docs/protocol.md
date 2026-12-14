# Protocol, version 1

Signaling uses a WebSocket at `/ws`. Every message is a JSON text frame:

```json
{"v": 1, "type": "join", "data": {"channel_id": 2}}
```

`v` is increased with every incompatible change, and a server refuses other versions. Clients
must ignore message types they do not know. Messages are limited to 64 KiB.

## Connecting

1. The client sends `hello` within 10 seconds. Anything else first is an error.
2. The server answers `welcome`, or `error` and closes the connection.
3. The client sends `media_offer`, the server answers `media_answer`.

The server sends WebSocket pings every 15 seconds and drops clients that are silent for 40.
Losing the media connection ends the session as well.

## Client to server

| Type | Data | Meaning |
|---|---|---|
| `hello` | `nickname`, `password` or `account_password` (both optional) | Log in as a guest or with an account |
| `join` | `channel_id` | Switch channel |
| `set_state` | `muted`, `deafened` | Deafened implies not speaking |
| `media_offer` | `sdp` | Once per connection |
| `set_whisper` | `id`, `session_ids`, `channel_ids` | Who hears packets marked with `id`, see [Whispering](#whispering) |
| `send_channel_message` | `channel_id`, `text` | Only to the channel one is in |
| `send_private_message` | `session_id`, `text` | |
| `create_channel` | `name`, `temporary`, `parent_id` (optional) | The creator of a temporary channel joins it |
| `delete_channel` | `channel_id` | Includes its subchannels |
| `move_user` | `session_id`, `channel_id` | |
| `kick` | `session_id`, `reason` (optional) | |
| `ban` | `session_id`, `reason`, `minutes` (both optional) | Forever without `minutes` |

`password` is the server password for guests. `account_password` logs in to the account called
`nickname` and makes the server password unnecessary. See [permissions.md](permissions.md) for
who may do what.

Nicknames have 1 to 32 characters, without control or invisible formatting characters, and are
unique regardless of case.

## Server to client

| Type | Data |
|---|---|
| `welcome` | `session_id`, `server_name`, `channels` [Channel], `users` [User] |
| `media_answer` | `sdp` |
| `user_joined` | `user`: User |
| `user_left` | `session_id` |
| `user_moved` | `session_id`, `channel_id` |
| `user_state` | `session_id`, `muted`, `deafened` |
| `channel_message` | `from`: session id, `channel_id`, `text` |
| `private_message` | `from`, `to`: session ids, `text` |
| `channel_created`, `channel_changed` | `channel`: Channel |
| `channel_removed` | `channel_id` |
| `permissions` | `server` [name], `channels` [{`channel_id`, `permissions` [name]}] |
| `error` | `code`, `message` |

Channel: `id`, `name`, `temporary`, `parent_id` (the channel it is in, null on the top level; that
one may come later in the list or disappear first). Before a channel is removed, everybody in it is moved.

`permissions` says what the receiver may do. It follows `welcome` and is repeated after changes.
`channels` lists only those where the permissions are not the ones in `server`. Clients use it to
show what is possible; the server checks every request anyway.

User: `session_id`, `nickname`, `account_id` (null for guests), `channel_id`, `muted`, `deafened`. The `users` in `welcome`
include the receiver. Changes are sent to everyone, including whoever caused them.

Error codes: `unsupported_version`, `bad_message`, `not_authenticated`, `authentication_failed`,
`invalid_nickname`, `nickname_in_use`, `server_full`, `unknown_channel`, `media_failed`,
`account_required` (the nickname belongs to an account), `too_many_attempts`, `too_many_messages`, `kicked`, `banned`,
`permission_denied`, `invalid_request`, `name_taken`, `not_found`, `unavailable` (no database).
After `kicked` and `banned` the server closes the connection, and clients must not reconnect on
their own. Their `message` is the reason given by the moderator and may be empty.

## Text messages

Senders receive their own messages as well, which confirms the delivery. The text is plain: clients
must not interpret it as HTML or anything else. It has 1 to 2000 characters and may contain line
breaks; the server removes other control characters and those that change the writing direction.

`channel_id` protects against surprises: whoever is moved while writing gets `unknown_channel`,
instead of telling it to the wrong people.

Ten messages may follow each other directly, then one per second. Whatever is above that is not
delivered and answered with `too_many_messages`. The server neither stores messages nor logs them.

## Whispering

Clients choose beforehand who hears them with `set_whisper`: single people, and everyone who is in
one of the channels at the time of speaking; at most 64 entries. A packet is whispered if it has a
CSRC, which must be the `id` of the last `set_whisper`. Such packets only go to those chosen;
packets with another `id` are dropped. They never go to the channel of the speaker instead.

The mark is in the packets because a message over the WebSocket can arrive later than the voice.
Clients should therefore use a new `id` whenever they choose other people.

`set_whisper` replaces the previous choice, also when it is refused, and is not confirmed. With
empty lists it only ends the previous one. Somebody who is not connected any more is ignored.

## Media

The client offers one `sendonly` audio section for the microphone and up to 32 `recvonly` ones
(slots). The server is ICE-lite with a single UDP address and bundles everything on it.

- Opus with payload type **111**, 48 kHz, 10 or 20 ms per packet
- At most 120 packets per second and 1275 bytes of payload; more is discarded
- The first CSRC of packets to clients is the `session_id` of the speaker. When it changes, the
  slot has been given to somebody else and decoder state must be reset
- A second CSRC, always 1, means that the packet was whispered
- The marker bit starts a talkspurt
- Clients announce their SSRC in the offer, the server those of all slots in the answer
