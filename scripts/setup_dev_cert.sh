#!/usr/bin/env bash
set -euo pipefail

# One-time setup: creates a stable local self-signed code-signing identity
# ("SpatterShot Local Dev") in the user's login keychain so macOS TCC keeps
# Screen Recording permission across local rebuilds of SpatterShot.app.
CERT_NAME="SpatterShot Local Dev"

if security find-identity -v -p codesigning 2>/dev/null | grep -q "\"$CERT_NAME\""; then
  echo "OK: '$CERT_NAME' already exists in your login keychain."
  exit 0
fi

TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/spattershot_cert.XXXXXX")"
trap 'rm -rf "$TMP_DIR"' EXIT

cat > "$TMP_DIR/cert.cfg" <<EOF
[req]
distinguished_name = dn
x509_extensions = v3_ext
prompt = no

[dn]
CN = $CERT_NAME

[v3_ext]
basicConstraints = critical,CA:FALSE
keyUsage = critical,digitalSignature
extendedKeyUsage = critical,codeSigning
EOF

openssl req -x509 -newkey rsa:2048 -nodes -sha256 -days 3650 \
  -config "$TMP_DIR/cert.cfg" \
  -keyout "$TMP_DIR/key.pem" \
  -out "$TMP_DIR/cert.pem"

openssl pkcs12 -export -legacy \
  -inkey "$TMP_DIR/key.pem" \
  -in "$TMP_DIR/cert.pem" \
  -passout pass:spattershot \
  -out "$TMP_DIR/cert.p12"

LOGIN_KC="$(security login-keychain | tr -d ' "')"
security import "$TMP_DIR/cert.p12" -k "$LOGIN_KC" -P spattershot -T /usr/bin/codesign
echo "==> Imported '$CERT_NAME' into $LOGIN_KC."
echo "==> Next: open Keychain Access, double-click '$CERT_NAME', expand Trust, and set 'Code Signing' to 'Always Trust'."
echo "==> Then run: ./scripts/bundle_macos.sh"
