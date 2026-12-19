# macOS packaging

Native Apple Silicon (and Intel) builds of Lunduke Space. Run this when a
milestone release asks for a Mac build. It is not part of the automatic
commit or pull-request CI.

    brew install meson ninja sdl3 cairo librsvg
    packaging/macos/build-macos.sh

That configures a release Meson build under `build-macos/`, runs
`meson test`, and writes `build-macos/LundukeSpace-<version>-macos-arm64.zip`
plus a `.sha256` file. Set `MACOS_DMG=1` to also write the `.dmg`.

Reuse an existing Meson build:

    BUILD_DIR=build packaging/macos/build-macos.sh

The zip contains `Lunduke Space.app` with SDL3, cairo and their non-system
libraries in `Contents/Frameworks`. Scores and settings go to
`~/Library/Application Support/lunduke-space/`.

## Signing

The default is ad-hoc signing (`codesign --sign -`) for local test builds.
A downloaded ad-hoc app is blocked by Gatekeeper: right-click the app and
choose Open, or run `xattr -dr com.apple.quarantine` on the bundle.

Store builds (Steam, itch.io, GOG) need a Developer ID Application identity:

    MACOS_SIGN_IDENTITY='Developer ID Application: Your Name (TEAMID)' \
      packaging/macos/build-macos.sh

That signs with Hardened Runtime, a secure timestamp, and the Steam
entitlements in `steam.entitlements`. Notarize and staple afterwards with
`notarytool` and `stapler` before uploading. Ship the `.app` (zip or dmg)
so Apple Silicon launches the arm64 slice.
