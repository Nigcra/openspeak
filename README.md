# OpenSpeak

An open-source, self-hosted voice chat platform: an alternative to TeamSpeak with
its own voice server and native clients.

> **Status: early development.** Voice works end to end, with a desktop client for Windows.
> Servers can be managed in the browser.

## What works today

- Voice server in Rust: one binary, channels, optional server password, always encrypted with a
  certificate it makes for itself
- Opus over WebRTC (ICE, DTLS-SRTP), forwarded without decoding
- Profiles instead of passwords: the client creates a key at its first start, and admins give
  it rights by its fingerprint
- Accounts, groups, permissions per server and channel, bans and an audit log, stored in an
  SQLite file the server creates itself
- Web interface for administration, in English and German, and an HTTP API
- Permanent and temporary channels, also inside each other; moving, removing and banning people
- Text messages in channels and between two people; the server keeps none of them
- Whispering to chosen people or channels while a key is held, without the own channel hearing it
- Screen sharing: whole screens or single windows at up to 60 frames per second and 1440p, for
  those in the channel who want to watch; up to four at once, side by side or in windows of
  their own. Their sound can be shared too, with a volume of its own for each viewer (Windows 10
  2004 and later). Windows clients encode in H.264 on the graphics card when they can, which
  leaves the processor free for games, and in VP9 on the processor otherwise
- Files directly between clients, encrypted from end to end; through the server's relay when
  there is no direct way, and never stored there
- Away detection: whoever leaves the computer alone for a while is shown as away and moved to
  the AFK channel, and back when they return
- Links like `openspeak://voice.example.org#<key>` join a server with one click (Windows, with
  the installer), and bring the key of its certificate along. The overview of the web interface
  shows the link of the server, to send to others
- Channel isolation, mute and deafen enforced by the server; limits against flooding with
  messages and against hopping between channels, set in the web interface
- C++ client core: adaptive jitter buffer, error correction and concealment for lost
  packets, voice activation, push-to-talk, per-user volume, switching devices mid-call
- Echo cancellation, noise suppression and automatic volume
- Desktop client (Qt 6, English and German): channels, who is speaking, volume per person,
  settings, automatic reconnecting, a list of recent and favorite servers, sounds for coming,
  going and messages, keys for muting the microphone and the sound in every program, and a
  size for the window and its text. A command line client exists as well.
- Bots: accounts that log in with a key, with a Python library and examples, and an HTTP request
  for scripts that only want to write something. Bots can play music, which clients play in
  stereo
- Prometheus metrics with a Grafana dashboard, and the load of the last hour in the web
  interface

See [docs/roadmap.md](docs/roadmap.md) for what is missing and in which order it is planned.

## Build

**Web interface** (optional, before the server, which then contains it). On Windows, this
downloads Node.js into `.tools`:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build-web.ps1
```

Elsewhere, run `npm ci --ignore-scripts && npm run build` in `web/` with Node.js 22.12 or newer.

**Server** (Rust 1.94 or newer):

```sh
cd server
cargo build --release
```

**Client on Windows** (Visual Studio 2022 Build Tools with C++, CMake, Ninja, Git, Python).
The first run downloads Qt, builds all other dependencies and takes a while:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build-client.ps1
```

**Installer for Windows**, after the client. It downloads Inno Setup into `.tools` and writes
`client\build\installer\OpenSpeak-Setup-<version>.exe`. It installs only for the current user by
default, so that updates need no administrator rights; "for all users" needs them and adds a
firewall rule. Updates keep the choice of the first installation. `/VERYSILENT` installs without
questions, with `/CURRENTUSER` or `/ALLUSERS`. The client asks GitHub once a day for a newer
release, downloads it in the background after checking the SHA-256 checksum that GitHub gives for
it, and offers to install it now or when OpenSpeak is closed. A server that needs a newer client
says so, and the client offers the update right away. `/NOUPDATECHECK` turns all that off for the
computer, for companies that bring updates themselves.

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build-installer.ps1
```

The version is set in `client/CMakeLists.txt` only. A tag `v<version>` makes GitHub Actions publish
a release with the installer; its notes are the version's part of [CHANGELOG.md](CHANGELOG.md),
which the client shows under "What is new?". The installer is not signed yet, so Windows warns about an unknown
publisher; with a certificate, `OPENSPEAK_SIGN` signs it, see the script.

**Client on Linux** (tested on Ubuntu 24.04; global push-to-talk does not work there yet). The
first run downloads Qt and builds all other dependencies, too:

```sh
sudo apt install build-essential cmake nasm ninja-build pkg-config git curl zip unzip python3-venv \
    libgl-dev libegl-dev libxkbcommon-x11-0 libfontconfig1 libdbus-1-3 \
    libpulse0 libdrm2 libxext6 libxrandr2
scripts/build-client.sh
```

## Try it

On one machine:

```sh
server/target/release/openspeak-server
client/build/Release/openspeak
```

Connect to `127.0.0.1`. The first time, the client asks whether to trust the server's
certificate and shows its key, which the server prints when it starts. For a second person,
start the program again or use the command line client, which may go without encryption on the
same computer:

```sh
client/build/Release/openspeak-cli ws://127.0.0.1:9870/ws --name Bob
```

Two clients on one machine share a microphone and hear each other, so use headphones for
this test. Mute one of them if it gets confusing.

For other machines, listen on all interfaces:

```sh
openspeak-server --listen 0.0.0.0:9870
```

Anyone who reaches the server can then join as a guest. To make it private, add
`--password <secret>` (or set `OPENSPEAK_PASSWORD`); guests then need it, accounts do not.

- Open TCP 9870 (signaling) and UDP 9871 (voice) in the firewall, and for files UDP 9872 (STUN
  and TURN) and UDP 9880-9979 (relay). `--file-port` and `--relay-ports` change them,
  `--relay-ports none` allows only direct transfers and `--no-files` turns files off.
- Behind NAT or in a container, pass the public address with `--advertise-ip`.
- **Everything is encrypted.** At its first start the server makes a certificate for itself,
  valid for ten years and renewed with the same key, kept in the database and in backups. It
  prints the key of the certificate and a link with it, `openspeak://<address>:9870#<key>`,
  which the overview of the web interface shows as well. Clients that come by that link trust the
  server right away; others are asked once and shown the key to compare, and from then on
  refuse a server whose key changed. Browsers warn once about the certificate, and plain `http`
  goes on to `https`.
- With a certificate of an authority, such as Let's Encrypt, use `--tls-cert cert.pem --tls-key
  key.pem`: clients then trust it without asking. Behind a reverse proxy that encrypts,
  `--no-tls` together with `--trusted-proxy <address of the proxy>`: without it, everybody seems to
  come from the proxy, and limits for logins and bans do not work. The proxy has to pass on the
  address of the client in `X-Forwarded-For`. Clients only connect without encryption on the same computer, and clients older
  than 0.1.6 are told to update.
- A shared screen uses up to 12 Mbit/s, enough for 1440p at 60 frames per second, and the
  server sends that to every watcher. The "Server" page of the web interface changes the limit
  while people are connected; `--max-screen-kbps` sets it at the first start, or without a
  database, and 0 turns screen sharing off. With a database, groups and single people can get
  a limit of their own on the "Groups" and "Accounts" pages.
- People who are away are moved to the channel called AFK. `--afk-channel` chooses another one,
  and `--afk-channel ""` none. With a database it is chosen in the web interface instead.
- The server can hear and see everything it forwards; there is no end-to-end encryption.
- `/healthz` is reachable without a password. `/metrics` answers only on the server's own
  machine, and not through a proxy, unless `--metrics-token` lets Prometheus in from elsewhere; see
  [docs/monitoring.md](docs/monitoring.md).
- The desktop client writes what it does into `%LOCALAPPDATA%\OpenSpeak\logs`, without chat
  text or passwords, and a report there when it crashes. Settings → "Open log folder" shows it;
  nothing is sent anywhere. The symbols for reading a report of a release are attached to it as
  `OpenSpeak-<version>-symbols.zip`.

## Accounts

The server keeps accounts, permissions, bans and permanent channels in `openspeak.db`, an SQLite
file in the folder it is started from. It creates the file at the first start, together with the
account `admin` and a random password, which it shows once, in the console:

```
================================================================
 First start: created the account "admin" in the group Admin
 Password: dGkJ5-R2fXM-WPbjw-Qqmnn
 Log in at https://127.0.0.1:9870/ and change it there.
 The browser warns once about the certificate the server made for itself.
```

Accounts, groups and permissions are managed at that address in the browser. People in the desktop client need no account: the client creates a profile at its first
start, and the server lists it under "Accounts" on the first visit, ready to be put into
groups. Right-clicking channels and people in the client manages them. [docs/permissions.md](docs/permissions.md) explains how
permissions work.

- `--admin-name` chooses another name for the first account.
- `--name` and `--max-users` count only at the first start; afterwards the "Server" page of the web
  interface changes them. That page also shows the channels with everybody in them, to move,
  mute, kick and ban people and to arrange channels by dragging them.
- `openspeak-server account password admin` sets a new password, also while the server runs.
  `openspeak-server account add Alice --group Admin` creates another account. Further
  administrators can also be created on the "Accounts" page: a new account in the group Admin.
- Under "My account" every account with a password can add an authenticator app, so that logging
  in also needs a code from the phone. `openspeak-server account reset-two-factor admin` turns it
  off again for somebody who lost their phone.
- `--database-url sqlite://path/file.db` puts the file elsewhere. One file belongs to one server.
- `--no-database` keeps nothing: any profile is let in, everybody may do everything, and the channels come
  from `--channel` at every start. For trying things out.

### Backups

The "Server" page downloads a backup: one JSON file with accounts, groups, permissions,
channels, bans, bots and the audit log, but not who is connected. It holds the password hashes,
the keys of authenticator apps and the key of the certificate, so keep it where only you can read it. Restoring a file replaces all of that in one step:

- The state before is saved first, as `openspeak-before-restore-<time>.json` next to the
  SQLite file.
- Everybody is disconnected for a moment and connects again; web logins end.
- The file also moves a server to another machine.

With Docker, [compose.yaml](compose.yaml) runs the server with its file in a volume. The comment at its top says which settings it needs; `docker compose logs server`
shows the first password.

Bots are created on the "Bots" page, or with `openspeak-server account bot Helper`, which prints
the bot's key once. [docs/bots.md](docs/bots.md) shows how to write one.

`openspeak-server --help` lists all server options, `/help` the command line client's commands.

## Test

```sh
cd server && cargo test                 # includes real WebRTC sessions
```

[GitHub Actions](.github/workflows) runs these tests as well: server, web interface, bots and the
Docker image on Linux, the client with its installer on Windows. The Linux client is on hold and
is built only when the Client workflow is started by hand with "linux" ticked.

Tests with a database use SQLite files of their own, see
`server/crates/server/tests/database.rs`.

PostgreSQL is put aside for now and comes back later. Its code is still there, behind the Cargo
feature `postgres`, which is off by default: `cargo build --features openspeak-server/postgres`
builds a server that takes `postgres://` URLs again, and `OPENSPEAK_TEST_DATABASE_URL` then runs the
database tests against it as well. Neither CI nor Docker builds it.

```powershell
scripts\test-server.ps1                 # server tests, including those with a database
scripts\build-web.ps1 -Test             # web interface in a real browser (Edge)
scripts\build-client.ps1                # also runs the client's tests; the windows need a server build
scripts\e2e.ps1                         # C++ clients against the server, with and without encryption (Linux: e2e.sh)
scripts\test-installer.ps1              # installs, updates and uninstalls the installer silently
```

## Translate

After changing texts in `client/app`, run `cmake --build --preset windows --target
update_translations` in `client/` and translate the new entries in `client/app/i18n`.

## Documentation

- [Architecture](docs/architecture.md)
- [Protocol](docs/protocol.md)
- [Accounts and permissions](docs/permissions.md)
- [HTTP API](docs/api.md)
- [Bots](docs/bots.md)
- [Monitoring](docs/monitoring.md)
- [Testing the Windows client by hand](docs/testing-windows.md) (German)
- [Roadmap](docs/roadmap.md)

## License

[AGPL-3.0](LICENSE). If you run a modified server for others, you must offer them its source.
