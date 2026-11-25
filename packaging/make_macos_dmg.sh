#!/bin/sh
# Builds Ont-EQ-<version>-macOS.dmg: a disk image holding an installer package that puts the AU into
# ~/Library/Audio/Plug-Ins/Components and the VST3 into ~/Library/Audio/Plug-Ins/VST3 (no admin password).
# Usage: sh packaging/make_macos_dmg.sh <Ont-EQ.component> <Ont-EQ.vst3> <version> <output dir>
# Set DEVELOPER_ID_APP / DEVELOPER_ID_INSTALLER to sign; otherwise the bundles are signed ad-hoc and the
# package is unsigned, so Gatekeeper asks the user to allow it once (see the read-me written below).
set -eu
AU="$1"; VST3="$2"; VERSION="$3"; OUT="$4"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ID="com.ontivum.plugins.OntEQ"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$OUT" "$WORK/pkgs" "$WORK/res" "$WORK/scripts" "$WORK/dmg"

sign() {
  if [ -n "${DEVELOPER_ID_APP:-}" ]; then
    codesign --force --deep --options runtime --timestamp -s "$DEVELOPER_ID_APP" "$1"
  else
    codesign --force --deep -s - "$1"
  fi
}

# One component package per format, installed relative to the user's home folder.
component() { # <bundle> <ext> <install location> [scripts dir]
  stage="$WORK/stage-$2"; mkdir -p "$stage"
  ditto "$1" "$stage/$(basename "$1")"
  sign "$stage/$(basename "$1")"
  pkgbuild --analyze --root "$stage" "$WORK/$2.plist"
  # Never let Installer "upgrade" a copy of the same bundle found elsewhere on disk.
  /usr/libexec/PlistBuddy -c "Delete :0:BundleIsRelocatable" "$WORK/$2.plist" 2>/dev/null || true
  /usr/libexec/PlistBuddy -c "Add :0:BundleIsRelocatable bool false" "$WORK/$2.plist"
  pkgbuild --root "$stage" --component-plist "$WORK/$2.plist" --identifier "$ID.$2" \
    --version "$VERSION" --install-location "$3" ${4:+--scripts "$4"} "$WORK/pkgs/OntEQ-$2.pkg"
}

# Make Logic and other AU hosts see the new build without a restart of the registrar.
printf '#!/bin/sh\nkillall -9 AudioComponentRegistrar 2>/dev/null\nexit 0\n' > "$WORK/scripts/postinstall"
chmod +x "$WORK/scripts/postinstall"

component "$AU" au "/Library/Audio/Plug-Ins/Components" "$WORK/scripts"
component "$VST3" vst3 "/Library/Audio/Plug-Ins/VST3"

cp "$ROOT/packaging/Readme.rtf" "$WORK/res/License.rtf"
cat > "$WORK/distribution.xml" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<installer-gui-script minSpecVersion="2">
  <title>Ont-EQ $VERSION</title>
  <license file="License.rtf"/>
  <options customize="allow" rootVolumeOnly="true" hostArchitectures="arm64"/>
  <domains enable_anywhere="false" enable_currentUserHome="true" enable_localSystem="false"/>
  <volume-check><allowed-os-versions><os-version min="12.0"/></allowed-os-versions></volume-check>
  <choices-outline><line choice="au"/><line choice="vst3"/></choices-outline>
  <choice id="au" title="Audio Unit (Logic Pro, GarageBand)"><pkg-ref id="$ID.au"/></choice>
  <choice id="vst3" title="VST3 (Ableton Live, FL Studio, Reaper, Cubase)"><pkg-ref id="$ID.vst3"/></choice>
  <pkg-ref id="$ID.au" version="$VERSION">OntEQ-au.pkg</pkg-ref>
  <pkg-ref id="$ID.vst3" version="$VERSION">OntEQ-vst3.pkg</pkg-ref>
</installer-gui-script>
EOF

PKG="$WORK/dmg/Install Ont-EQ.pkg"
productbuild --distribution "$WORK/distribution.xml" --package-path "$WORK/pkgs" --resources "$WORK/res" \
  ${DEVELOPER_ID_INSTALLER:+--sign "$DEVELOPER_ID_INSTALLER"} "$PKG"

cp "$ROOT/LICENSE.md" "$WORK/dmg/License (AGPL-3.0).md"
cat > "$WORK/dmg/Read me first.txt" <<EOF
Ont-EQ $VERSION (open beta) for macOS 12 or newer on Apple Silicon

1. Double-click "Install Ont-EQ.pkg" and follow the steps. It installs for your user only, so no admin
   password is needed:
     Audio Unit -> ~/Library/Audio/Plug-Ins/Components/Ont-EQ.component
     VST3       -> ~/Library/Audio/Plug-Ins/VST3/Ont-EQ.vst3
2. If macOS says the package "can't be opened" or "is not from an identified developer": click Done,
   open System Settings > Privacy & Security, scroll down and click "Open Anyway" next to Ont-EQ,
   then open the package again. This beta is not notarized by Apple yet.
3. Open your DAW and rescan plug-ins. In Logic Pro, if Ont-EQ is missing:
   Settings > Plug-in Manager > Reset & Rescan Selection.

Uninstall: delete the two files listed in step 1.
Source code and bug reports: https://github.com/Paxie-5/Ont-EQ
Ont-EQ is a modified version of ZL Equalizer by ZL Audio, licensed under the GNU AGPL v3.0.
EOF

DMG="$OUT/Ont-EQ-$VERSION-macOS.dmg"
rm -f "$DMG"
hdiutil create -volname "Ont-EQ $VERSION" -srcfolder "$WORK/dmg" -fs HFS+ -format UDZO -ov "$DMG" >/dev/null
if [ -n "${DEVELOPER_ID_APP:-}" ]; then codesign --force --timestamp -s "$DEVELOPER_ID_APP" "$DMG"; fi
[ -s "$DMG" ] || { echo "DMG was not created" >&2; exit 1; }
echo "$DMG"
