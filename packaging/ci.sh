#!/usr/bin/env bash
# ci.sh homebrew|aur|debian: build a recipe from this checkout, install it, run it.
set -euxo pipefail
cd "$(dirname "$0")/.."
version=$(sed -n 's/^#define ZT_VERSION *"\(.*\)".*/\1/p' src/zt_ctx.h)
out=$(mktemp -d)
tar=$out/zyterm-$version.tar.gz
# As GitHub packs a tag. Not `git archive`: the containers have no git.
mkdir "$out/zyterm-$version"
cp -R CHANGELOG.md LICENSE Makefile README.md contrib docs include packaging src tests \
    "$out/zyterm-$version/"
tar -C "$out" -czf "$tar" "zyterm-$version"

case $1 in
homebrew)
    packaging/update.sh "$version" "file://$tar"
    export HOMEBREW_NO_AUTO_UPDATE=1 HOMEBREW_NO_INSTALL_CLEANUP=1
    brew tap-new --no-git local/zyterm
    cp packaging/homebrew/zyterm.rb "$(brew --repository local/zyterm)/Formula/"
    brew trust local/zyterm 2>/dev/null || true
    brew install --build-from-source local/zyterm/zyterm
    brew test local/zyterm/zyterm
    # Not online checks: the release it will point to does not exist yet.
    brew style local/zyterm
    ;;
aur)
    packaging/update.sh "$version" "file://$tar"
    useradd -m builder
    cp packaging/aur/PKGBUILD /home/builder/
    chmod -R a+rX "$out"
    cp "$tar" /home/builder/
    chown -R builder /home/builder
    pacman -Sy --noconfirm --needed namcap
    su builder -c 'cd && makepkg --noconfirm && namcap PKGBUILD *.pkg.tar.zst'
    pacman -U --noconfirm /home/builder/zyterm-"$version"-*.pkg.tar.zst
    ;;
debian)
    apt-get update -qq
    apt-get install -y -qq --no-install-recommends build-essential curl debhelper devscripts lintian
    packaging/update.sh "$version" "file://$tar"
    cp "$tar" "$out/zyterm_$version.orig.tar.gz"
    cp -R packaging/debian "$out/zyterm-$version/debian"
    (cd "$out/zyterm-$version" && debuild -us -uc --lintian-opts -i --fail-on error)
    apt-get install -y "$out"/zyterm_"$version"-*.deb
    ;;
esac
zyterm --version
