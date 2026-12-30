#!/bin/sh
set -eu
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
touch "$dir/żółć.txt" "$dir/README" "$dir/other.txt"
result=$(./bin/far-mask 'Ż*.TXT' "$dir")
test "$result" = 'żółć.txt'
if ./bin/far-mask '*' "$dir/missing" 2>/dev/null; then
	exit 1
fi
ln -s missing "$dir/dangling"
test "$(./bin/far-mask 'dang*' "$dir")" = dangling
touch "$dir/$(printf '\377')"
./bin/far-mask '*' "$dir" >/dev/null 2>"$dir/warnings"
grep -q 'Skipped entries: 1' "$dir/warnings"
