#!/usr/bin/env bash
# Runs two C++ clients against a real server on this machine, with and without TLS.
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

echo '--- without TLS'
start
"$client" ws://127.0.0.1:19870/ws e2e || { cat "$temp/server.log"; exit 1; }
stop

openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -days 2 -subj /CN=localhost \
    -addext subjectAltName=DNS:localhost -keyout "$temp/key.pem" -out "$temp/cert.pem" 2>/dev/null
echo '--- with TLS'
start --tls-cert "$temp/cert.pem" --tls-key "$temp/key.pem"
"$client" wss://localhost:19870/ws e2e "$temp/cert.pem" || { cat "$temp/server.log"; exit 1; }
echo '--- the same certificate without trusting it must be refused'
if "$client" wss://localhost:19870/ws e2e; then
    echo 'the client accepted an untrusted certificate' >&2
    exit 1
fi
stop
echo 'all passed'
