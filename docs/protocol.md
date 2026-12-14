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
| `hello` | `nickname`, `password` (optional) | Log in |
| `join` | `channel_id` | Switch channel |
| `set_state` | `muted`, `deafened` | Deafened implies not speaking |
| `media_offer` | `sdp` | Once per connection |

Nicknames have 1 to 32 characters, without control or invisible formatting characters, and are
unique regardless of case.

## Server to client

| Type | Data |
|---|---|
| `welcome` | `session_id`, `server_name`, `channels` [{`id`, `name`}], `users` [User] |
| `media_answer` | `sdp` |
| `user_joined` | `user`: User |
| `user_left` | `session_id` |
| `user_moved` | `session_id`, `channel_id` |
| `user_state` | `session_id`, `muted`, `deafened` |
| `error` | `code`, `message` |

User: `session_id`, `nickname`, `channel_id`, `muted`, `deafened`. The `users` in `welcome`
include the receiver. Changes are sent to everyone, including whoever caused them.

Error codes: `unsupported_version`, `bad_message`, `not_authenticated`, `authentication_failed`,
`invalid_nickname`, `nickname_in_use`, `server_full`, `unknown_channel`, `media_failed`.

## Media

The client offers one `sendonly` audio section for the microphone and up to 32 `recvonly` ones
(slots). The server is ICE-lite with a single UDP address and bundles everything on it.

- Opus with payload type **111**, 48 kHz, 10 or 20 ms per packet
- At most 120 packets per second and 1275 bytes of payload; more is discarded
- Packets to clients carry exactly one CSRC: the `session_id` of the speaker. When it changes,
  the slot has been given to somebody else and decoder state must be reset
- The marker bit starts a talkspurt
- Clients announce their SSRC in the offer, the server those of all slots in the answer
