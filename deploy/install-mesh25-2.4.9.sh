#!/usr/bin/env bash
#
# Mesh25 2.4.9 — installer for a LiaisonOS node.
# Author : Sylvain Deguire (VA2OPS)
#
# 2.4.9 = Mesh25 goes fully OFFLINE:
#   - node right-click → offline operator-name bubble (reads license.csv)
#   - 🗺 Map toggle → offline basemap drawn from .mbtiles (read directly, no server)
#   (QRZ + Google-Maps browser items removed.)
#
# This is a BINARY-only update (modes/menu are unchanged from 2.4.8). It:
#   - backs up the current /usr/local/bin/Mesh25, installs the new one (md5-verified)
#   - ensures the NEW runtime dep the map needs: libqt6sql6 + libqt6sql6-sqlite
#     (Qt's SQLite driver — without it the Map button simply stays disabled)
#   - checks (warns, never fatal) that the offline DATA is present:
#       callsign DB  : license.csv
#       map tiles    : *.mbtiles
#
# Usage:
#   ./install-mesh25-2.4.9.sh [path-to-Mesh25]   # install (binary auto-found if omitted)
#   ./install-mesh25-2.4.9.sh --undo             # restore the most recent 2.4.9 backup
#
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
BIN_DST="/usr/local/bin/Mesh25"
BK_ROOT="$HOME/.cache/liaisonos/backups"
TS="$(date +%Y%m%d-%H%M%S)"

red(){ printf '\033[1;31m%s\033[0m\n' "$*"; }
grn(){ printf '\033[1;32m%s\033[0m\n' "$*"; }
yel(){ printf '\033[1;33m%s\033[0m\n' "$*"; }
cya(){ printf '\033[1;36m%s\033[0m\n' "$*"; }

# ───────────────────────────── undo ──────────────────────────────────────────
if [[ "${1:-}" == "--undo" ]]; then
    last="$(ls -1dt "$BK_ROOT"/mesh25-2.4.9-* 2>/dev/null | head -1 || true)"
    [[ -z "$last" ]] && { red "No 2.4.9 backup found under $BK_ROOT"; exit 1; }
    yel "Restoring from $last"
    if [[ -f "$last/Mesh25" ]]; then
        sudo install -m755 "$last/Mesh25" "$BIN_DST"; grn "  restored $BIN_DST"
    elif [[ -f "$last/Mesh25.absent" ]]; then
        sudo rm -f "$BIN_DST"; grn "  removed $BIN_DST (was absent before install)"
    fi
    grn "Undo complete. Relaunch Mesh25 to pick up the restored binary."
    exit 0
fi

# ──────────────────────────── locate binary ──────────────────────────────────
BIN_SRC="${1:-}"
if [[ -z "$BIN_SRC" ]]; then
    for c in "$HERE/Mesh25" "$HERE/../Mesh25-build/Mesh25" "$HOME/LiaisonOS/apps/Mesh25-build/Mesh25"; do
        [[ -f "$c" ]] && { BIN_SRC="$c"; break; }
    done
fi
[[ -n "$BIN_SRC" && -f "$BIN_SRC" ]] || { red "Mesh25 binary not found (put it next to this script or pass its path)."; exit 1; }

# ──────────────────────────── preflight ──────────────────────────────────────
cya "── Preflight ──"
file -b "$BIN_SRC" | grep -q ELF || { red "$BIN_SRC is not an ELF binary"; exit 1; }
grn "  binary: $BIN_SRC"
# sanity: this is the 2.4.9 (offline) build
if ! grep -qa "SELECT tile_data" "$BIN_SRC"; then
    yel "  note: binary has no .mbtiles reader string — is this really the 2.4.9 build?"
fi

# ──────────────────── NEW 2.4.9 dependency: Qt SQLite driver ──────────────────
cya "── Map dependency — Qt SQLite driver (libqt6sql6 + libqt6sql6-sqlite) ──"
have_plugin() { ls /usr/lib/*/qt6/plugins/sqldrivers/libqsqlite.so >/dev/null 2>&1; }
sql_missing="$(ldd "$BIN_SRC" 2>/dev/null | awk '/libQt6Sql.*not found/{print}')"
if [[ -n "$sql_missing" ]] || ! have_plugin; then
    yel "  Qt SQL / SQLite driver missing — the 🗺 Map needs it."
    if sudo apt-get install -y libqt6sql6 libqt6sql6-sqlite >/dev/null 2>&1; then
        grn "  installed libqt6sql6 + libqt6sql6-sqlite"
    else
        yel "  could not install (offline?). Before using the map, run:"
        echo "        sudo apt-get install -y libqt6sql6 libqt6sql6-sqlite"
    fi
    have_plugin && grn "  SQLite driver present now" || yel "  still missing — map will stay disabled until installed"
else
    grn "  present"
fi
# any other unresolved libs?
miss="$(ldd "$BIN_SRC" 2>/dev/null | awk '/not found/{print $1}' | sort -u || true)"
[[ -n "$miss" ]] && { yel "  other unresolved libs:"; echo "$miss" | sed 's/^/      /'; }

# ──────────────────────────── backup + install ───────────────────────────────
cya "── Backup + install ──"
BK="$BK_ROOT/mesh25-2.4.9-$TS"; mkdir -p "$BK"
if [[ -f "$BIN_DST" ]]; then cp -a "$BIN_DST" "$BK/Mesh25"; grn "  backed up old binary → $BK/Mesh25"
else : > "$BK/Mesh25.absent"; yel "  no previous binary (fresh install)"; fi
sudo install -D -m755 "$BIN_SRC" "$BIN_DST"
[[ "$(md5sum < "$BIN_SRC")" == "$(sudo md5sum < "$BIN_DST")" ]] || { red "  md5 mismatch after install!"; exit 1; }
grn "  installed $BIN_DST"

# ──────────────────────── offline DATA presence (warn only) ──────────────────
cya "── Offline data check (features degrade gracefully if absent) ──"
cs=""
for p in /opt/emcomm-tools-api/data/license.csv "$HOME/emcomm-tools/downloads/license.csv" \
         "$HOME/.local/share/emcomm-tools/data/license.csv"; do
    [[ -f "$p" ]] && { cs="$p"; break; }
done
[[ -n "$cs" ]] && grn "  callsign DB : $cs" || yel "  callsign DB : not found → operator bubble shows 'not installed'"
tiles=""
for d in "$HOME/.local/share/emcomm-tools/mbtileserver/tilesets" "$HOME/mbtiles" \
         "$HOME/emcomm-tools/mbtiles" /opt/emcomm-tools/mbtiles /usr/share/emcomm-tools/mbtiles; do
    n=$(ls "$d"/*.mbtiles 2>/dev/null | wc -l); [[ "$n" -gt 0 ]] && { tiles="$d ($n)"; break; }
done
[[ -n "$tiles" ]] && grn "  map tiles   : $tiles" || yel "  map tiles   : none found → 🗺 Map button stays disabled"

cya "── Done — Mesh25 2.4.9 installed ──"
cat <<EOF

  Click a node for the offline operator bubble; hit 🗺 Map for the offline basemap.
  If Mesh25 is open, close + relaunch it to run the new binary.

  Undo:  $0 --undo   (restores $BK/Mesh25)
EOF
grn "all done"
