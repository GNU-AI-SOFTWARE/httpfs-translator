#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org>
#
# generate-certs.sh — phase 9.3: generate self-signed TLS certificates
# for gnuai-api development and testing.
#
# Usage: ./scripts/generate-certs.sh [output-dir] [hostname]
#
# For production, use certificates from a real CA (Let's Encrypt, etc.)
# or your organization's PKI.  NEVER use these self-signed certs in
# production.

set -eu

OUTDIR="${1:-.}"
HOSTNAME="${2:-localhost}"
DAYS=365

# HOSTNAME lands verbatim in the OpenSSL config file: a newline or
# '=' in it would inject arbitrary config directives.  Allow only
# DNS-label characters.
case "$HOSTNAME" in
    ''|*[!A-Za-z0-9.-]*)
        echo "generate-certs: invalid hostname: '$HOSTNAME'" >&2
        exit 2
        ;;
esac

mkdir -p "$OUTDIR"

CERT="$OUTDIR/server.crt"
KEY="$OUTDIR/server.key"
CSR="$OUTDIR/server.csr"
CONF="$OUTDIR/openssl-san.cnf"

# Generate a config with SAN (Subject Alternative Name) for modern clients
cat > "$CONF" <<EOF
[req]
distinguished_name = req_distinguished_name
req_extensions = v3_req
prompt = no

[req_distinguished_name]
CN = $HOSTNAME
O = GNU AI
OU = Development
C = FR

[v3_req]
keyUsage = digitalSignature, keyEncipherment
extendedKeyUsage = serverAuth
subjectAltName = @alt_names

[alt_names]
DNS.1 = $HOSTNAME
DNS.2 = localhost
IP.1 = 127.0.0.1
EOF

echo "generate-certs: creating self-signed certificate for '$HOSTNAME' (valid $DAYS days)"
echo "  cert: $CERT"
echo "  key:  $KEY"

# Generate private key (RSA 4096).  umask 077: the key must never be
# briefly world-readable between creation and the chmod below.
( umask 077 && openssl genrsa -out "$KEY" 4096 2>/dev/null )

# Generate CSR and self-signed certificate
openssl req -new -key "$KEY" -out "$CSR" -config "$CONF" 2>/dev/null
openssl x509 -req -in "$CSR" -signkey "$KEY" -out "$CERT" \
    -days "$DAYS" -extensions v3_req -extfile "$CONF" 2>/dev/null

chmod 600 "$KEY"
chmod 644 "$CERT"

echo ""
echo "✅ Certificate generated:"
openssl x509 -in "$CERT" -noout -subject -dates -ext subjectAltName 2>/dev/null
echo ""
echo "⚠️  SELF-SIGNED certificate — for development/testing only!"
echo "   For production, use a real CA (Let's Encrypt, etc.)"
echo ""
echo "Usage with gnuai-api:"
echo "  gnuai-api --port 8443 --tls --cert $CERT --key $KEY --orchestrate /orchestrate --db /db"
