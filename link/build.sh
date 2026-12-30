#!/bin/bash
# Builds cloudy-link, or runs its tests. Needs Go and patch.
# Usage: build.sh WORK_DIRECTORY [test]
# The program is then in WORK_DIRECTORY. GOOS=windows builds the one for Windows.
set -euo pipefail
source=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
work=$(cd "$1" && pwd)
if command -v cygpath > /dev/null; then work=$(cygpath -m "$work"); fi # Go needs Windows paths.
cd "$source"

# go.sum pins and checks the download. The patched copy is then used in its place.
go mod download tailscale.com github.com/tailscale/tailcat
original=$(go list -m -f '{{.Dir}}' tailscale.com)
patched=$work/tailscale
version=$(echo "$original" && cat direct-only.patch open-first.patch)
if [ "$(cat "$patched/.patched" 2> /dev/null)" != "$version" ]; then
  if [ -d "$patched" ]; then chmod -R u+w "$patched"; rm -rf "$patched"; fi
  cp -r "$original" "$patched"
  chmod -R u+w "$patched"
  for change in direct-only.patch open-first.patch; do
    patch --quiet --fuzz=0 -d "$patched" -p1 < "$change"
  done
  echo "$version" > "$patched/.patched"
fi
cp go.mod "$work/link.mod"
cp go.sum "$work/link.sum"
go mod edit -replace "tailscale.com=$patched" "$work/link.mod"

export CGO_ENABLED=0 GOTMPDIR=$work/tmp # /tmp can be too small.
mkdir -p "$GOTMPDIR"
if [ "${2:-}" = test ]; then
  go vet -modfile "$work/link.mod" .
  go test -modfile "$work/link.mod" -count=1 -timeout 100s .
  (cd "$patched" && go test -count=1 -run TestOpeners ./wgengine/magicsock)
  exit
fi
# Leaves out the parts of Tailscale that Tailcat does not use.
cat "$(go list -m -f '{{.Dir}}' github.com/tailscale/tailcat)/build-tags.txt" > "$work/tags"
go build -modfile "$work/link.mod" -trimpath -tags "$(cat "$work/tags")" -ldflags "-s -w" \
  -o "$work/cloudy-link$(go env GOEXE)" .
