#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Build lunduke-space_<version>_amd64.deb into packaging/debs/ (repo-local),
# the same way Lunduke City 2 builds its LCOS package.
# Does NOT seed an LCOS live image (that is done by hand).
#
# debian/changelog is the source of truth for the version: the package
# version (for example 0.1.1-1) and the upstream version (0.1.1) are read
# from its top entry. meson.build and the newest AppStream <release> have
# to name the same upstream version.
set -eu

ROOT="$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

deb_ver=$(dpkg-parsechangelog -S Version)
# Upstream version: drop an epoch (N:) and the Debian revision (last -N).
upstream_ver=${deb_ver#*:}
case "$upstream_ver" in
  *-*) upstream_ver=${upstream_ver%-*} ;;
esac
if [ -z "$upstream_ver" ]; then
  echo "packaging/build-deb.sh: cannot read a version from debian/changelog" >&2
  exit 1
fi

# Same check as the other LCOS apps: meson upstream version and the
# debian/changelog package version have to name this release.
meson_ver=$(sed -n "s/^  version: '\(.*\)',/\1/p" meson.build | head -n 1)
if [ "$meson_ver" != "$upstream_ver" ]; then
  echo "packaging/build-deb.sh: meson.build version is '$meson_ver', but debian/changelog is $deb_ver (upstream $upstream_ver)" >&2
  exit 1
fi

if ! grep -q "<release version=\"${upstream_ver}\"" data/com.lunduke.LundukeSpace.metainfo.xml; then
  echo "packaging/build-deb.sh: metainfo has no <release version=\"${upstream_ver}\">" >&2
  exit 1
fi

VERSION="$deb_ver"
PKGNAME="lunduke-space_${VERSION}_amd64"
BUILD="$ROOT/build-deb"
DEST="$ROOT/packaging/src/lunduke-space"
DEB_DIR="$ROOT/packaging/debs"

# bindnow (-Wl,-z,now in LDFLAGS) and fortify (-D_FORTIFY_SOURCE in CPPFLAGS).
# Meson reads CFLAGS, CXXFLAGS, CPPFLAGS and LDFLAGS. optimize=-lto drops the
# vendor LTO default; it is not part of those two flags.
export DEB_BUILD_MAINT_OPTIONS="hardening=+all"
export DEB_BUILD_OPTIONS="${DEB_BUILD_OPTIONS:+$DEB_BUILD_OPTIONS }optimize=-lto"
export CFLAGS="$(dpkg-buildflags --get CFLAGS) -fno-ident"
export CXXFLAGS="$(dpkg-buildflags --get CXXFLAGS) -fno-ident"
export CPPFLAGS="$(dpkg-buildflags --get CPPFLAGS)"
export LDFLAGS="$(dpkg-buildflags --get LDFLAGS)"

# Some images point c++ at clang, which is not linked to libstdc++.
# This package is built with g++ (debian/control Build-Depends: g++).
if [ -z "${CXX:-}" ]; then
  if command -v c++ >/dev/null 2>&1 && c++ --version 2>&1 | head -n 1 | grep -qi clang; then
    if command -v g++ >/dev/null 2>&1; then
      export CXX=g++
    fi
  fi
fi

# Headless suite. smoke and ui_test also set these in tests/meson.build.
export SDL_VIDEODRIVER=dummy
export SDL_AUDIODRIVER=dummy
export SDL_RENDER_DRIVER=software

rm -rf "$BUILD"
meson setup "$BUILD" --prefix=/usr --buildtype=release -Dstrip=true
meson compile -C "$BUILD"
meson test -C "$BUILD" --print-errorlogs

rm -rf "$DEST"
meson install -C "$BUILD" --destdir "$DEST"

if [ -f "$DEST/usr/bin/lunduke-space" ]; then
  strip --remove-section=.comment "$DEST/usr/bin/lunduke-space"
fi

# Machine-readable copyright and the Debian changelog. Do not ship the
# full GPL text (COPYING) under /usr/share/doc.
mkdir -p "$DEST/usr/share/doc/lunduke-space" "$DEST/usr/share/man/man6"
rm -f "$DEST/usr/share/doc/lunduke-space/COPYING"
cp "$ROOT/debian/copyright" "$DEST/usr/share/doc/lunduke-space/copyright"
gzip -9n -c "$ROOT/debian/changelog" > "$DEST/usr/share/doc/lunduke-space/changelog.Debian.gz"
gzip -9n -c "$ROOT/debian/lunduke-space.6" > "$DEST/usr/share/man/man6/lunduke-space.6.gz"
# Not a Debian upload, so the initial changelog does not close an ITP bug.
mkdir -p "$DEST/usr/share/lintian/overrides"
cp "$ROOT/debian/lunduke-space.lintian-overrides" \
  "$DEST/usr/share/lintian/overrides/lunduke-space"
chmod 0644 "$DEST/usr/share/doc/lunduke-space/copyright" \
  "$DEST/usr/share/doc/lunduke-space/changelog.Debian.gz" \
  "$DEST/usr/share/man/man6/lunduke-space.6.gz" \
  "$DEST/usr/share/lintian/overrides/lunduke-space"
if [ -e "$DEST/usr/share/doc/lunduke-space/COPYING" ]; then
  echo "packaging/build-deb.sh: COPYING must not be installed under /usr/share/doc" >&2
  exit 1
fi

mkdir -p "$DEST/debian"
cp "$ROOT/debian/control" "$DEST/debian/control"

SHLIBS="$(
  cd "$DEST"
  dpkg-shlibdeps --ignore-missing-info -O \
    -e usr/bin/lunduke-space
)"
SHLIBS_DEPS="${SHLIBS#shlibs:Depends=}"

SIZE="$(du -sk "$DEST/usr" | awk '{print $1}')"

mkdir -p "$DEST/DEBIAN"
cat > "$DEST/DEBIAN/control" << CTRL
Package: lunduke-space
Version: ${VERSION}
Section: games
Priority: optional
Architecture: amd64
Installed-Size: ${SIZE}
Maintainer: LCOS <lcos@lunduke.com>
Homepage: https://lunduke.com
Depends: ${SHLIBS_DEPS}
Description: Lunduke Space, a one-player vector space shooter for LCOS
 Arcade space shooter drawn entirely in glowing vector lines. One player,
 a local high-score table, keyboard and gamepad. GPL-3.0-or-later.
CTRL

cat > "$DEST/DEBIAN/postinst" << 'POST'
#!/bin/sh
set -e
if [ "$1" = "configure" ]; then
  if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database -q /usr/share/applications >/dev/null 2>&1 || true
  fi
  if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -q /usr/share/icons/hicolor >/dev/null 2>&1 || true
  fi
fi
exit 0
POST
chmod 0755 "$DEST/DEBIAN/postinst"

(
  cd "$DEST"
  find usr -type f -print0 | sort -z | xargs -0 md5sum > DEBIAN/md5sums
)

rm -rf "$DEST/debian"

mkdir -p "$DEB_DIR"
fakeroot dpkg-deb --root-owner-group --build "$DEST" "$DEB_DIR/${PKGNAME}.deb"

echo "built $DEB_DIR/${PKGNAME}.deb"
