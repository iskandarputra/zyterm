# Packaging

One recipe per place. Each is built in CI from the current source (`packages` job in
`.github/workflows/ci.yml`), so they keep working between releases. How to publish them is in
[`docs/ops/RELEASE.md`](../docs/ops/RELEASE.md#package-channels).

| Directory | For | Published |
|---|---|---|
| `homebrew/` | Formula for a tap, macOS and Linux | [own tap](https://github.com/iskandarputra/homebrew-zyterm) |
| `aur/` | Arch User Repository | not yet |
| `debian/` | Debian source package, for a sponsor | not yet |

`update.sh VERSION` sets the version and the checksum of the release tarball in all three.
