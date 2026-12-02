#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Steam Deck build of Lunduke Space that runs inside the Steam Runtime 3
# "sniper" container (glibc 2.31) as well as on the SteamOS host.
#
#   packaging/deck/build-sniper.sh SDK_SYSROOT [PLATFORM_SYSROOT] [WORK_DIR]
#
# SDK_SYSROOT is an unpacked sniper SDK sysroot, the same tree as the
# registry.gitlab.steamos.cloud/steamrt/sniper/sdk image, from
#   https://repo.steampowered.com/steamrt3/images/<version>/
#     com.valvesoftware.SteamRuntime.Sdk-amd64,i386-sniper-sysroot.tar.gz
# (unpack with: tar --exclude='./dev/*' -xzf ... -C SDK_SYSROOT).
# PLATFORM_SYSROOT (optional) is the matching
#   com.valvesoftware.SteamRuntime.Platform-amd64,i386-sniper-sysroot.tar.gz,
# the runtime games actually run in; the package is smoke-tested there.
#
# The build runs packaging/deck/build-deck.sh with SDL_SYSTEM=1 inside the
# SDK with bubblewrap (an unprivileged mount namespace; no podman, docker or
# VM needed), so everything links against glibc 2.31 and the SDK's SDL3 and
# cairo, which are bundled. Then it checks the GLIBC symbol versions the
# game and its lib/ need, and runs the unit tests and the package smoke test
# inside the platform runtime.
# Needs: bwrap.
set -eu
[ $# -ge 1 ] || { sed -n '2,24p' "$0"; exit 2; }
sdk=$(cd "$1" && pwd)
platform=${2:-}
[ -z "$platform" ] || platform=$(cd "$platform" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/../.." && pwd)
work=$(mkdir -p "${3:-build-sniper}" && cd "${3:-build-sniper}" && pwd)
max_glibc=2.31

run_in() {  # run_in ROOT CMD...: in ROOT with the source read-only at /src and the work dir at /work
  root=$1
  shift
  bwrap --bind "$root" / --proc /proc --dev /dev --tmpfs /tmp \
    --ro-bind "$src" /src --bind "$work" /work --chdir /work \
    --unshare-pid --die-with-parent \
    --setenv HOME /work --setenv PATH /usr/bin:/bin --setenv LANG C.UTF-8 \
    --setenv JOBS "${JOBS:-4}" --setenv SDL_SYSTEM 1 \
    "$@"
}

grep -q sniper "$sdk/etc/os-release" || { echo "build-sniper.sh: $sdk is not a sniper SDK sysroot" >&2; exit 1; }
echo "== SDK: $(sed -n 's/^BUILD_ID=//p' "$sdk/etc/os-release")"
run_in "$sdk" /bin/sh /src/packaging/deck/build-deck.sh /work

# Every GLIBC_x.y the game and its bundled libraries ask for must be <= 2.31.
need=$(run_in "$sdk" /bin/sh -c 'for f in /work/pkg/LundukeSpace/bin/* /work/pkg/LundukeSpace/lib/*; do objdump -T "$f"; done' |
  sed -n 's/.*GLIBC_\([0-9.]*\).*/\1/p' | sort -t. -k1,1n -k2,2n -u | tail -n 1)
echo "== highest GLIBC symbol version needed: $need (sniper has $max_glibc)"
if [ "$(printf '%s\n%s\n' "$need" "$max_glibc" | sort -t. -k1,1n -k2,2n | tail -n 1)" != "$max_glibc" ]; then
  echo "build-sniper.sh: needs glibc $need, newer than sniper's $max_glibc" >&2
  exit 1
fi

if [ -n "$platform" ]; then
  echo "== in the sniper platform runtime: $(sed -n 's/^BUILD_ID=//p' "$platform/etc/os-release")"
  smoke_home=/tmp/home
  run_in "$platform" /bin/sh -c "
    set -e
    fails=0
    for t in /work/build/tests/*; do
      [ -f \"\$t\" ] && [ -x \"\$t\" ] || continue
      if \"\$t\" > /tmp/t.log 2>&1; then echo \"ok   \$(basename \$t): \$(tail -n 1 /tmp/t.log)\"; else echo \"FAIL \$(basename \$t)\"; cat /tmp/t.log; fails=1; fi
    done
    mkdir -p $smoke_home
    cd / && env HOME=$smoke_home SteamDeck=1 SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy SDL_RENDER_DRIVER=software \
      LUNDUKE_SPACE_SMOKE=1 /work/pkg/LundukeSpace/bin/lunduke-space
    env HOME=$smoke_home SteamDeck=1 SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy SDL_RENDER_DRIVER=software \
      LUNDUKE_SPACE_UI_TEST=1 /work/pkg/LundukeSpace/LundukeSpace.sh && echo 'ui_test ok (via LundukeSpace.sh)'
    exit \$fails
  "
fi
ls -l "$work"/LundukeSpace-*-deck-linux-x86_64.tar.gz
