# Packaging khat

Packaging assets for Debian/Ubuntu (`.deb`), AppImage, Flatpak/Flathub, and
Snap/Snap Store live here alongside the canonical AppStream metadata at
[`data/io.github.kodejeet.khat.metainfo.xml`](../data/io.github.kodejeet.khat.metainfo.xml).

## Validate AppStream metadata

```sh
appstreamcli validate --no-net data/io.github.kodejeet.khat.metainfo.xml
```

## Debian / Ubuntu (`.deb`)

```sh
./packaging/deb/build-deb.sh --out-dir dist
```

Install `dpkg-dev` for automatic library version checks. The Debian package uses epoch 1 so 0.1.5 upgrades the older 0.1.32 package.

Supports both legacy (`v0.1.32`: `khat` + `khat-settings`) and modular
(`khatd` + `khat` + `khat-settings`) trees. Install with:

```sh
sudo apt install ./dist/khat_<version>_amd64.deb
```

## AppImage

```sh
./packaging/appimage/build-appimage.sh --out-dir dist
```

Uses `linuxdeploy` and `linuxdeploy-plugin-qt` in `--appimage-extract-and-run`
mode (no FUSE required during build) and bundles `libqsqlite.so`, TLS, and
NetworkManager Qt6 plugins.

## Flatpak / Flathub

Manifest: [`packaging/flatpak/io.github.kodejeet.khat.yml`](flatpak/io.github.kodejeet.khat.yml)
(built from this checkout on `org.kde.Platform//6.11`).

```sh
flatpak install --system -y flathub org.kde.Platform//6.11 org.kde.Sdk//6.11
./packaging/flatpak/build-flatpak.sh --out-dir dist
flatpak install --user ./dist/io.github.kodejeet.khat-0.1.5-x86_64.flatpak
```

For Flathub submission, replace the local sources with the matching release archive and its verified SHA-256 digest.

## Snap / Snap Store

Manifest: [`snap/snapcraft.yaml`](../snap/snapcraft.yaml) (`base: core24`,
`confinement: strict`, `extensions: [kde-neon-qt6]`).

Build and upload with Snapcraft (requires `snapd` / LXD or remote build):

```sh
snapcraft pack
snapcraft login
snapcraft upload --release=edge khat_<version>_amd64.snap
```

The `v0.1.5` standalone `.snap` asset attached to the GitHub Release bundles
the compiled `v0.1.5` binaries and Qt 6 runtime libraries on `base: core26`.
Install a local `.snap` with:

```sh
sudo snap install --dangerous ./khat_<version>_amd64.snap
```

Note on Snap / Flatpak sandboxes: `systemctl --user` cannot manage host units
from inside strict confinement. Both packages launch the Settings window
directly and use `org.freedesktop.Notifications`, `org.freedesktop.secrets`
(GNOME Keyring), and `org.freedesktop.login1` (suspend/resume awareness).

## Checksums and GPG signatures

```sh
sha256sum dist/* > dist/SHA256SUMS
for f in dist/*; do
  gpg --armor --detach-sign --output "$f.asc" "$f"
done
```
