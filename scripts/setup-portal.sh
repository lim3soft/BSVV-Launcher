#!/bin/sh
set -eu
cd "$(dirname "$0")/../main"
umask 077
if [ ! -e portal_password.h ]; then
    password=$(openssl rand -hex 8)
    printf '#define PORTAL_AP_PASSWORD "%s"\n' "$password" > portal_password.h
fi
if [ -e portal_key.pem ] || [ -e portal_cert.pem ]; then
    echo "Portal files already exist. Leaving them unchanged." >&2
    exit 1
fi
tmp=$(mktemp -d .portal.XXXXXXXX)
trap 'rm -f "$tmp/key.pem" "$tmp/cert.pem"; rmdir "$tmp"' EXIT
openssl req -x509 -newkey rsa:2048 -nodes -days 3650 \
    -subj '/CN=192.168.168.1' -addext 'subjectAltName=IP:192.168.168.1' \
    -keyout "$tmp/key.pem" -out "$tmp/cert.pem"
mv "$tmp/key.pem" portal_key.pem
mv "$tmp/cert.pem" portal_cert.pem
