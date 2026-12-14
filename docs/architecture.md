# Architecture

## Overview

```
 client (C++)                                  server (Rust, one process)
 ┌──────────────────────────┐                  ┌──────────────────────────────┐
 │ cli / later: Qt 6        │                  │ control plane (server crate) │
 │ Session ── signaling ────┼── WebSocket ─────┼─ session ── hub              │
 │    │                     │                  │               │ routes       │
 │ AudioEngine ── Opus/RTP ─┼── SRTP over UDP ─┼─ media plane (media crate)   │
 │    │                     │                  └──────────────────────────────┘
 │ AudioDevices             │
 └──────────────────────────┘
```

Control and media plane are separate modules in **one process**. The components of the
original concept (channel manager, permission engine, ...) become crates or modules, not
network services: a server for a group of friends should be one binary, and voice should not
take extra hops.

## Control plane

`hub` owns the list of users and channels. Each change is applied, sent to all clients and
passed to the media plane under one lock, so everyone sees the same order of events. Clients
that stop reading are disconnected instead of slowing down the rest.

## Media plane

One task owns a single UDP socket and all WebRTC sessions (using
[str0m](https://github.com/algesten/str0m), which does no I/O of its own). The control plane
sets a `Route` per session: its channel, whether it may speak and whether it may hear. Without
a route nothing is forwarded, so mistakes fail towards silence.

**Slots.** Clients negotiate one sending stream and a fixed number of receiving streams
("slots", 8 by default). The server gives a slot to whoever is talking and takes it back after
they stop. Nobody joining, leaving or switching channels causes a renegotiation, and bandwidth
depends on the number of *simultaneous speakers*, not of users. If all slots are busy, further
speakers are not delivered to that listener (`openspeak_voice_packets_no_slot_total`).

**Who is speaking** is sent in the packet itself, as the RTP CSRC. A message over the WebSocket
could arrive after the audio and play it at another person's volume.

Sequence numbers are rewritten so that a slot looks like one continuous stream. Real packet
loss stays visible as a gap; packets withheld by the server do not.

## Audio path in the client

1. The sound card delivers 10 ms blocks into a lock-free queue.
2. The encoder thread applies gain and the voice gate, encodes with Opus and sends.
3. Incoming packets go to the jitter buffer of their slot.
4. The sound card asks for 10 ms; the engine decodes, mixes and limits.

The jitter buffer holds packets back by one frame plus the recently observed jitter (at most
200 ms). Missing packets are rebuilt from the error correction data in the next one, or
extrapolated. Surplus delay is removed by dropping single frames; time stretching would be
less audible and is planned.

## Latency

`scripts/e2e.ps1` measures from the microphone side of one engine to the speaker side of
another, through a real server on the same machine: **39 ms median** with 20 ms frames. That
excludes sound card buffers and the network. The server takes well under 1 ms per packet.
The target of 100 ms including sound cards and network has **not been measured yet**.

## Patched dependency

libdatachannel skips TLS certificate verification on Windows and only logs a warning.
`client/vcpkg-overlay` contains a patch that verifies against the Windows certificate store or
the file given with `--ca`. `scripts/e2e.ps1` checks that untrusted certificates are refused;
keep that test when updating the library.
