#!/bin/sh
# Prints the license of every module compiled into a Go binary, and of the Go
# standard library, so the notices ship inside the .eap next to the binary.
#
#   ci/go-notices.sh <title> [go list flags...] <package>
#
# Run it with the same GOOS/GOARCH and -tags as the build, so the list matches
# what was linked. Fails when a module has no license file, which needs review.
set -eu

title=$1
shift

rule() {
	printf '\n==============================================================================\n'
	printf '%s\n' "$1"
	printf '==============================================================================\n\n'
}

printf '%s\n\n' "$title"
printf 'The binary contains the Go modules below, each under its own license.\n'

rule "Go standard library and runtime $(go env GOVERSION)"
cat "$(go env GOROOT)/LICENSE"

go list -deps -f '{{with .Module}}{{if not .Main}}{{.Path}} {{.Version}} {{with .Replace}}{{.Dir}}{{else}}{{.Dir}}{{end}}{{end}}{{end}}' "$@" |
	sort -u |
	while read -r path version dir; do
		files=$(find "$dir" -maxdepth 1 -type f \( -iname 'LICENSE*' -o -iname 'LICENCE*' \
			-o -iname 'COPYING*' -o -iname 'NOTICE*' -o -iname 'PATENTS' \) | sort)
		if [ -z "$files" ]; then
			echo "go-notices: no license file in $path $version ($dir)" >&2
			exit 1
		fi
		rule "$path $version"
		for f in $files; do
			cat "$f"
			printf '\n'
		done
	done
