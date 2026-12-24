#!/usr/bin/env sh
# Unit tests for the OpenVPN netstack helper: camera dial. Also checks which version
# the client tells the server.
# Run by CI (build.yml) and by acap-build.sh before every release.
set -eu
cd "$(dirname "$0")/../app/netstack"
# The server must see the version of the OpenVPN3 core, never a text of our own.
# Dockerfile.openvpn3 checks that the core's version is the pinned one.
if [ "$(grep -c 'guiVersion = ' ../probe/tun_probe.cpp)" != 1 ] ||
	! grep -q 'config\.guiVersion = OPENVPN_VERSION;' ../probe/tun_probe.cpp; then
	echo 'tun_probe.cpp must report OPENVPN_VERSION as guiVersion' >&2
	exit 1
fi
unformatted=$(gofmt -l .)
if [ -n "$unformatted" ]; then
	echo 'not gofmt-clean:' >&2
	echo "$unformatted" >&2
	exit 1
fi
go vet ./...
go test -race -count=1 ./...
