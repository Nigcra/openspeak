# Roadmap

The order puts technical risk first. Each step should leave something usable.

1. **Voice slice** (done): server, protocol, client core, command line client.
2. **Audio quality** (mostly done): echo cancellation, noise suppression, automatic volume,
   time stretching, tests with simulated networks. Still open: listening tests with real
   voices and rooms, and latency measured including sound cards.
3. **Desktop client** (done for Windows): Qt 6 on top of `openspeak_core`, settings,
   reconnecting, German translation. Still open: Linux build with global push-to-talk,
   continuous integration, installer.
4. **Identity and permissions**: PostgreSQL, accounts, groups, permissions with deterministic
   inheritance where deny wins, audit log, bans, persistent and temporary channels.
5. **Administration**: REST API, web interface (React), dashboards, Docker image.
6. **Features**: whisper, private messages, file transfer, AFK detection, bot API.

## Known limits of the current state

- Only IPv4 has been tested, and the server advertises a single address.
- No rate limit on logins or signaling messages. Use a strong password on public servers.
- Channels are fixed at startup, and nothing is stored.
- The Linux client has not been built or tested yet.
- The device opened by default follows the system, but a device that is unplugged while
  selected explicitly is not replaced automatically.
