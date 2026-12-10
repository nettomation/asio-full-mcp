#!/bin/bash
# Copyright 2026 Ocenasek Labs, s.r.o.
# SPDX-License-Identifier: Apache-2.0
# Generates a local CA + a TLS server certificate signed by it (for the MCP server).
# MCP clients must trust certs/ca.pem (their "CA certificate" / ssl_verify setting).
# Usage: ./gen_certs.sh [--force]
set -euo pipefail
cd "$(dirname "$0")"
DIR=certs
mkdir -p "$DIR"

if [[ -f $DIR/server.pem && "${1:-}" != "--force" ]]; then
    echo "Certificates already exist in $DIR/ (use --force to regenerate)."
    exit 0
fi

HOST=$(hostname)
IPS=$(hostname -I 2>/dev/null || true)
SAN="DNS:localhost,DNS:${HOST},DNS:${HOST}.local,IP:127.0.0.1"
for ip in $IPS; do [[ $ip == *.* ]] && SAN="$SAN,IP:$ip"; done

# 1. Local CA (only (re)created if missing or --force)
if [[ ! -f $DIR/ca.pem || "${1:-}" == "--force" ]]; then
    openssl req -x509 -newkey rsa:2048 -nodes -sha256 -days 3650 \
        -keyout $DIR/ca-key.pem -out $DIR/ca.pem \
        -subj "/CN=asio-full-mcp Local CA" \
        -addext "basicConstraints=critical,CA:TRUE" \
        -addext "keyUsage=critical,keyCertSign,cRLSign" \
        -addext "subjectKeyIdentifier=hash" 2>/dev/null
fi

# 2. Server key + cert signed by the CA
openssl req -newkey rsa:2048 -nodes -sha256 \
    -keyout $DIR/server-key.pem -out $DIR/server.csr -subj "/CN=localhost" 2>/dev/null
cat > $DIR/server.ext <<EOF
basicConstraints=critical,CA:FALSE
keyUsage=critical,digitalSignature,keyEncipherment
extendedKeyUsage=serverAuth
subjectAltName=$SAN
subjectKeyIdentifier=hash
authorityKeyIdentifier=keyid
EOF
openssl x509 -req -in $DIR/server.csr -CA $DIR/ca.pem -CAkey $DIR/ca-key.pem \
    -CAcreateserial -out $DIR/server.pem -days 825 -sha256 -extfile $DIR/server.ext 2>/dev/null
rm -f $DIR/server.csr $DIR/server.ext
chmod 600 $DIR/*-key.pem

echo "Created $DIR/server.pem (SAN: $SAN), signed by $DIR/ca.pem"
