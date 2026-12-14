# Roadmap

The order puts technical risk first. Each step should leave something usable.

1. **Voice slice** (done): server, protocol, client core, command line client.
2. **Audio quality** (mostly done): echo cancellation, noise suppression, automatic volume,
   time stretching, tests with simulated networks. Still open: listening tests with real
   voices and rooms, and latency measured including sound cards.
3. **Desktop client** (done for Windows): Qt 6 on top of `openspeak_core`, settings,
   reconnecting, German translation. Still open: Linux build with global push-to-talk,
   continuous integration, installer.
4. **Identity and permissions** (done): PostgreSQL, accounts, groups, permissions where deny
   wins, audit log, bans, permanent and temporary channels, HTTP API.
5. **Administration**: web interface (React) on top of the HTTP API, dashboards, Docker image.
   Until then, groups and rules can only be changed through the API.
6. **Features**: whisper, private messages, file transfer, AFK detection, bot API.

## Known limits of the current state

- Only IPv4 has been tested, and the server advertises a single address.
- Failed logins are limited, but not the number of connections or signaling messages.
- Without a database, channels are fixed at startup, and nothing is stored.
- People cannot register themselves or change their password in the desktop client.
- The Linux client has not been built or tested yet.
- The device opened by default follows the system, but a device that is unplugged while
  selected explicitly is not replaced automatically.
