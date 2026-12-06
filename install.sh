#!/bin/sh
set -e

REPO="thesyncim/DeskRec"
APP_NAME="DeskRec.app"
INSTALL_DIR="/Applications"
TMP_DIR="$(mktemp -d)"

cleanup() {
    rm -rf "$TMP_DIR"
}
trap cleanup EXIT

echo "Downloading latest DeskRec..."
ZIP_URL="https://github.com/${REPO}/releases/latest/download/DeskRec.zip"
curl -fsSL "$ZIP_URL" -o "${TMP_DIR}/DeskRec.zip"

echo "Installing to ${INSTALL_DIR}/${APP_NAME}..."
rm -rf "${INSTALL_DIR}/${APP_NAME}"
ditto -xk "${TMP_DIR}/DeskRec.zip" "$INSTALL_DIR"

echo "Launching DeskRec..."
open "${INSTALL_DIR}/${APP_NAME}"
echo "Done! Look for the waveform icon in your menu bar."
