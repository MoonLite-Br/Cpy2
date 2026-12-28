#!/bin/sh
# HTTPS client against a local `openssl s_server`. usage: run.sh CPY2_BINARY
# Skipped (exit 0) when the openssl command is not installed.
command -v openssl >/dev/null 2>&1 || { echo "skip  https (no openssl command)"; exit 0; }
here=$(cd "$(dirname "$0")" && pwd)
bin=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
dir=$(mktemp -d) || exit 1
openssl req -x509 -newkey rsa:2048 -nodes -keyout "$dir/key.pem" -out "$dir/cert.pem" -days 1 -subj /CN=localhost \
  -addext "subjectAltName=DNS:localhost,IP:127.0.0.1" >/dev/null 2>&1 || { echo "FAIL  https (certificate)"; exit 1; }
port=$((20000 + $$ % 20000))
openssl s_server -quiet -www -accept "$port" -cert "$dir/cert.pem" -key "$dir/key.pem" >/dev/null 2>&1 &
server=$!
trap 'kill $server 2>/dev/null; rm -rf "$dir"' EXIT
sleep 1
out=$(timeout 60 "$bin" "$here/client.cpi" "$port" "$dir/cert.pem" 2>&1)
kill $server 2>/dev/null
wait $server 2>/dev/null
openssl s_server -quiet -rev -accept "$port" -cert "$dir/cert.pem" -key "$dir/key.pem" >/dev/null 2>&1 &
server=$!
sleep 1
out="$out
$(timeout 60 "$bin" "$here/duplex.cpi" "$port" "$dir/cert.pem" 2>&1)"
if [ "$out" = "$(cat "$here/expected.out")" ]; then echo "ok    https"; exit 0; fi
printf 'FAIL  https\n%s\n' "$out"
exit 1
