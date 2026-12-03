#!/bin/bash
# Generate and Ed25519-sign update.json for a Brinewell GitHub Release.
#
# Usage:
#   ./scripts/package-update-manifest.sh --dmg build/Brinewell-0.3.2.dmg \
#       [--release-notes build/Brinewell-0.3.2-release-notes.md] \
#       [--key ~/.config/brinewell/update-signing.key] \
#       [--key-id brinewell-release-2026-v1] \
#       [--repo Coulin9/Brinewell] \
#       [--info-plist Info.plist] \
#       [--asset-url URL] [--notes-url URL] \
#       [--output build/update.json]
set -euo pipefail
source "$(cd "$(dirname "$0")/.." && pwd)/scripts/lib/common.sh"

DMG=""
RELEASE_NOTES=""
KEY_PATH="${BRINEWELL_UPDATE_SIGNING_KEY:-$HOME/.config/brinewell/update-signing.key}"
KEY_ID="${BRINEWELL_UPDATE_KEY_ID:-brinewell-release-2026-v1}"
REPO="Coulin9/Brinewell"
INFO_PLIST="$ROOT/Info.plist"
ASSET_URL=""
NOTES_URL=""
OUTPUT="$ROOT/build/update.json"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --dmg) DMG="$2"; shift 2 ;;
        --release-notes) RELEASE_NOTES="$2"; shift 2 ;;
        --key) KEY_PATH="$2"; shift 2 ;;
        --key-id) KEY_ID="$2"; shift 2 ;;
        --repo) REPO="$2"; shift 2 ;;
        --info-plist) INFO_PLIST="$2"; shift 2 ;;
        --asset-url) ASSET_URL="$2"; shift 2 ;;
        --notes-url) NOTES_URL="$2"; shift 2 ;;
        --output) OUTPUT="$2"; shift 2 ;;
        -h|--help) sed -n '2,12p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) die "unknown argument: $1" ;;
    esac
done

[[ -n "$DMG" ]] || die "--dmg is required"
[[ -f "$DMG" ]] || die "DMG not found: $DMG"
[[ -f "$INFO_PLIST" ]] || die "Info.plist not found: $INFO_PLIST"
[[ -f "$KEY_PATH" ]] || die "signing key not found: $KEY_PATH (generate with scripts/tools/brinewell-update-sign.swift keygen --out '$KEY_PATH')"

SIGN_TOOL="$ROOT/scripts/tools/brinewell-update-sign.swift"
[[ -x "$SIGN_TOOL" ]] || die "missing executable signing tool: $SIGN_TOOL"

TEMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/brinewell-manifest.XXXXXX")"
trap 'rm -rf "$TEMP_DIR"' EXIT
PAYLOAD_JSON="$TEMP_DIR/payload.json"

DMG_SHA256="$(sha256_file "$DMG")"
DMG_SIZE="$(stat -f %z "$DMG")"
DMG_NAME="$(basename "$DMG")"
PUBLISHED_AT="$(date -u +"%Y-%m-%dT%H:%M:%SZ")"

python3 - "$INFO_PLIST" "$DMG_NAME" "$DMG_SIZE" "$DMG_SHA256" "$PUBLISHED_AT" "$REPO" "$ASSET_URL" "$NOTES_URL" "$RELEASE_NOTES" "$ROOT/CHANGELOG.md" "$PAYLOAD_JSON" <<'PY'
import json
import plistlib
import re
import sys
from pathlib import Path

info_plist, dmg_name, dmg_size, dmg_sha256, published_at, repo, asset_url, notes_url, notes_path, changelog_path, out_path = sys.argv[1:12]

plist = plistlib.loads(Path(info_plist).read_bytes())
version = str(plist["CFBundleShortVersionString"]).strip()
build = int(str(plist["CFBundleVersion"]).strip())
min_macos = str(plist.get("LSMinimumSystemVersion", "26.0")).strip()

if not asset_url:
    asset_url = f"https://github.com/{repo}/releases/download/v{version}/{dmg_name}"
if not notes_url:
    notes_url = f"https://github.com/{repo}/releases/tag/v{version}"

def clean_section(text: str) -> str:
    lines = []
    for line in text.splitlines():
        if re.match(r"^\s*#{2,4}\s+(Install\s*/\s*upgrade|安装\s*/\s*升级|Source code|源码)\b", line, re.I):
            break
        if re.match(r"^\s*Asset:\s+`", line) or re.match(r"^\s*文件：`", line):
            break
        if re.match(r"^\s*\*\*English\*\*\s*\|\s*\[简体中文\]", line):
            continue
        lines.append(line)
    return "\n".join(lines).strip()

release_notes = {}
if notes_path and Path(notes_path).is_file():
    raw = Path(notes_path).read_text(encoding="utf-8")
    zh_marker = re.search(r"^###\s+简体中文\s*$", raw, re.M)
    if zh_marker:
        en_raw = raw[:zh_marker.start()]
        en_raw = re.sub(r"^##\s+Brinewell\s+[^\n]+\n+", "", en_raw, count=1)
        en_raw = re.sub(r"\n---\s*$", "", en_raw.strip())
        zh_raw = raw[zh_marker.end():]
        en_clean = clean_section(en_raw)
        zh_clean = clean_section(zh_raw)
        if en_clean:
            release_notes["en"] = en_clean
        if zh_clean:
            release_notes["zh-Hans"] = zh_clean
    else:
        cleaned = clean_section(raw)
        if cleaned:
            release_notes["en"] = cleaned
elif Path(changelog_path).is_file():
    raw = Path(changelog_path).read_text(encoding="utf-8")
    pattern = rf"^##\s+{re.escape(version)}\s*$"
    match = re.search(pattern, raw, re.M)
    if match:
        rest = raw[match.end():]
        next_header = re.search(r"^##\s+", rest, re.M)
        section = rest[:next_header.start()] if next_header else rest
        cleaned = section.strip()
        if cleaned:
            release_notes["zh-Hans"] = cleaned

payload = {
    "schemaVersion": 1,
    "channel": "stable",
    "version": version,
    "build": build,
    "publishedAt": published_at,
    "minimumMacOS": min_macos,
    "releaseNotesURL": notes_url,
    "releaseNotes": release_notes,
    "asset": {
        "name": dmg_name,
        "url": asset_url,
        "size": int(dmg_size),
        "sha256": dmg_sha256.lower(),
    },
}

Path(out_path).write_text(json.dumps(payload, indent=2, ensure_ascii=False, sort_keys=True) + "\n", encoding="utf-8")
PY

mkdir -p "$(dirname "$OUTPUT")"
"$SIGN_TOOL" sign \
    --key "$KEY_PATH" \
    --key-id "$KEY_ID" \
    --payload "$PAYLOAD_JSON" \
    --out "$OUTPUT"

# Verify immediately against the public key derived from KEY_PATH and check it is
# registered in Sources/BrinewellCore/AppUpdateManifest.swift.
PUBKEY="$("$SIGN_TOOL" pubkey --key "$KEY_PATH")"
"$SIGN_TOOL" verify --public-key "$PUBKEY" --key-id "$KEY_ID" --in "$OUTPUT" >/dev/null
if ! grep -Fq "$PUBKEY" "$ROOT/Sources/BrinewellCore/AppUpdateManifest.swift"; then
    warn "signing public key ($PUBKEY) was not found in AppUpdateManifest.swift!"
fi

log "signed update manifest: ${OUTPUT#"$ROOT"/} (keyID=$KEY_ID, sha256=$DMG_SHA256)"
