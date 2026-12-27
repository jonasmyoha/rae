#!/usr/bin/env bash
# checks/networkTrustAnchor/run.sh (not run by checks/run.sh: it starts a TLS server first): a test CA
# and a certificate it issued for localhost, a second CA that issued nothing here, `openssl
# s_server -www` on a free port with that certificate, then Main.rae against it (lib/net
# networkOpenTrusting: a server with a CA of its own). Exits as Main.rae does.
set -euo pipefail
cd "$(dirname "$0")/../.."
RAE="${RAE_BIN:-compiler/bin/rae}"
OPENSSL="$(command -v /opt/homebrew/opt/openssl@3/bin/openssl || command -v openssl)"
work=$(mktemp -d -t rae_trust_anchor_XXXXXX)
server=""
trap '[ -n "$server" ] && kill "$server" 2>/dev/null; rm -rf "$work"' EXIT
cd "$work"
"$OPENSSL" req -x509 -newkey rsa:2048 -nodes -days 2 -subj "/CN=Rae check CA" -keyout ca.key -out ca.pem 2>/dev/null
"$OPENSSL" req -x509 -newkey rsa:2048 -nodes -days 2 -subj "/CN=Rae other CA" -keyout other.key -out other.pem 2>/dev/null
"$OPENSSL" req -newkey rsa:2048 -nodes -subj "/CN=localhost" -keyout server.key -out server.csr 2>/dev/null
printf 'subjectAltName=DNS:localhost,IP:127.0.0.1\nextendedKeyUsage=serverAuth\nbasicConstraints=CA:FALSE\n' > server.ext
"$OPENSSL" x509 -req -in server.csr -CA ca.pem -CAkey ca.key -CAcreateserial -days 2 -extfile server.ext -out server.pem 2>/dev/null
port=$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()')
"$OPENSSL" s_server -accept "127.0.0.1:$port" -cert server.pem -key server.key -www -quiet >/dev/null 2>&1 &
server=$!
for _ in $(seq 1 50); do nc -z 127.0.0.1 "$port" 2>/dev/null && break; sleep 0.1; done
cd - >/dev/null
TRUST_CHECK_PORT="$port" TRUST_CHECK_CA="$work/ca.pem" TRUST_CHECK_OTHER_CA="$work/other.pem" \
  "$RAE" run checks/networkTrustAnchor/Main.rae
