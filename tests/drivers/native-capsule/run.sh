#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

set -eu
verify=$(realpath "$1")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
umask 077

openssl req -x509 -newkey ML-DSA-65 -noenc -subj /CN=ASS-test -days 1 \
	-keyout root.key -out root.pem
openssl x509 -in root.pem -outform DER -out root.der
"$verify" fixture image
openssl cms -sign -binary -md sha512 -in image -outform DER -out signature.der \
	-signer root.pem -inkey root.key
"$verify" image signature.der root.der

openssl req -config /dev/null -x509 -newkey ML-DSA-65 -noenc -subj /CN=ASS-test -days 1 \
	-addext basicConstraints=critical,CA:FALSE -addext keyUsage=critical,cRLSign \
	-keyout crl.key -outform DER -out crl.der
"$verify" reject-anchor crl.der

openssl req -config /dev/null -x509 -newkey ML-DSA-65 -noenc -subj /CN=ASS-CA -days 1 \
	-addext basicConstraints=critical,CA:TRUE -addext keyUsage=critical,keyCertSign \
	-keyout ca.key -out ca.pem
openssl x509 -in ca.pem -outform DER -out ca.der
openssl cms -sign -binary -md sha512 -in image -outform DER -out ca-signature.der \
	-signer ca.pem -inkey ca.key
"$verify" image ca-signature.der ca.der reject

openssl req -x509 -newkey rsa:2048 -noenc -subj /CN=ASS-test -days 1 \
	-keyout rsa.key -out rsa.pem 2>rsa.log
openssl x509 -in rsa.pem -outform DER -out rsa.der
openssl cms -sign -binary -md sha512 -in image -outform DER -out rsa-signature.der \
	-signer rsa.pem -inkey rsa.key
"$verify" image rsa-signature.der rsa.der reject
