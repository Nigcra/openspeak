#!/usr/bin/env bash
# Runs two C++ clients against a real server on this machine, with and without encryption.
# Build both sides in release mode first. Does not need a sound card. See e2e.ps1 for Windows.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
server="$root/server/target/release/openspeak-server"
client="$root/client/build/Release/openspeak-e2e"
for program in "$server" "$client"; do
    [ -x "$program" ] || { echo "$program is missing, build it first" >&2; exit 1; }
done
temp=$(mktemp -d)
pid=
trap '[ -z "$pid" ] || kill "$pid" 2>/dev/null || true; rm -rf -- "${temp:?}"' EXIT

start() {
    "$server" --listen 127.0.0.1:19870 --media-port 19871 --password e2e "$@" >"$temp/server.log" 2>&1 &
    pid=$!
    sleep 1
    kill -0 "$pid" || { cat "$temp/server.log"; exit 1; }
}
stop() {
    kill "$pid"
    wait "$pid" || { echo "the server did not stop cleanly" >&2; exit 1; }
    pid=
}

echo '--- unencrypted, which only this computer may do'
start --no-database
"$client" ws://127.0.0.1:19870/ws e2e || { cat "$temp/server.log"; exit 1; }
# Without a database the server makes a new certificate at every start, and logs its key.
key=$(grep -o 'certificate key [A-Za-z0-9_-]\{43\}' "$temp/server.log" | cut -d' ' -f3)
[ -n "$key" ] || { echo 'the server did not log the key of its certificate' >&2; exit 1; }
echo '--- encrypted with the certificate the server made for itself'
"$client" wss://127.0.0.1:19870/ws e2e "$key" || { cat "$temp/server.log"; exit 1; }
echo '--- without trusting the key, or with another one, there is no connection'
for other in '' AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA; do
    if "$client" wss://127.0.0.1:19870/ws e2e $other; then
        echo 'the client accepted a certificate it does not trust' >&2
        exit 1
    fi
done
stop
echo 'all passed'
