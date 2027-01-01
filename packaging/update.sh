#!/usr/bin/env bash
# update.sh VERSION [TARBALL_URL]: put a version and its checksum into all recipes.
set -euo pipefail
cd "$(dirname "$0")"
version=${1:?usage: update.sh VERSION [TARBALL_URL]}
url=${2:-https://github.com/iskandarputra/zyterm/archive/refs/tags/v$version.tar.gz}
tmp=$(mktemp)
trap 'rm -f "$tmp"' EXIT
curl -fsSL "$url" -o "$tmp"
sum=$( (sha256sum "$tmp" 2>/dev/null || shasum -a 256 "$tmp") | cut -d' ' -f1)
edit() { # a portable sed -i
    sed "$2" "$1" >"$tmp" && cat "$tmp" >"$1"
}
edit homebrew/zyterm.rb "s|^  url .*|  url \"$url\"|; s|^  sha256 .*|  sha256 \"$sum\"|"
edit aur/PKGBUILD "s|^pkgver=.*|pkgver=$version|; s|^pkgrel=.*|pkgrel=1|; s|^sha256sums=.*|sha256sums=('$sum')|"
edit debian/changelog "1s|([^)]*)|($version-1)|"
echo "version $version, sha256 $sum"
