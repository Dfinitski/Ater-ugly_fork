#!/bin/bash
# Install AetherSDR (ANAN fork) from the DMG -- build 1077.
# Copies AetherSDR.app from this disk image to /Applications (replacing an
# older copy), removes the download quarantine so macOS lets it open, and
# starts it. Asks for the password only when /Applications is not writable.
# Also runs from Terminal without any Gatekeeper prompt:
#   bash "/Volumes/AetherSDR ANAN/Install AetherSDR.command"

set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$HERE/AetherSDR.app"
DST="/Applications/AetherSDR.app"

echo "AetherSDR (ANAN fork) installer"
echo

if [ ! -d "$SRC" ]; then
    echo "AetherSDR.app is not next to this script ($HERE)."
    echo "Open the AetherSDR disk image and run Install AetherSDR from there."
    read -r -p "Press Return to close. " _
    exit 1
fi

while pgrep -xq AetherSDR; do
    echo "AetherSDR is running. Quit it, then press Return (or Ctrl+C to stop)."
    read -r _
done

SUDO=""
if [ ! -w /Applications ] || { [ -e "$DST" ] && [ ! -w "$DST" ]; }; then
    echo "Applications is not writable for this user: macOS will ask for your password."
    SUDO="sudo"
fi

if [ -e "$DST" ]; then
    echo "Replacing the AetherSDR in Applications (your settings are kept)."
    $SUDO rm -rf "$DST" || { echo "Could not remove the old copy."; read -r -p "Press Return to close. " _; exit 1; }
fi

echo "Copying AetherSDR to Applications ..."
if ! $SUDO ditto "$SRC" "$DST"; then
    echo "Copying failed."
    read -r -p "Press Return to close. " _
    exit 1
fi

# The app is signed ad hoc, not notarized: without the quarantine mark macOS
# opens it without the "cannot be verified" / "is damaged" stop.
$SUDO xattr -dr com.apple.quarantine "$DST" 2>/dev/null || true

echo "Done. Starting AetherSDR ..."
open "$DST"
echo
echo "You can close this window and eject the AetherSDR disk image."
