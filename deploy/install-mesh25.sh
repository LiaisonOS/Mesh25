#!/usr/bin/env bash
#
# Mesh25 — installer for a LiaisonOS node.
# Author : Sylvain Deguire (VA2OPS)
#
# Installs:
#   - the Mesh25 binary        -> /usr/local/bin/Mesh25
#   - the three mode defs      -> /opt/emcomm-tools/conf/modes.d/chat-mesh25*.json
#
# Additive + reversible: chattervox is untouched (rollback path). Re-runnable.
# Backs up anything it overwrites to ~/.cache/liaisonos/backups/mesh25-<ts>/.
#
# Usage:
#   ./install-mesh25.sh [path-to-Mesh25-binary]   # install (binary auto-found if omitted)
#   ./install-mesh25.sh --undo                     # restore the most recent backup
#
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
BIN_DST="/usr/local/bin/Mesh25"
MODES_DST="/opt/emcomm-tools/conf/modes.d"
BK_ROOT="$HOME/.cache/liaisonos/backups"

red(){ printf '\033[31m%s\033[0m\n' "$*"; }
grn(){ printf '\033[32m%s\033[0m\n' "$*"; }
yel(){ printf '\033[33m%s\033[0m\n' "$*"; }

# ---------------------------------------------------------------- undo --------
if [[ "${1:-}" == "--undo" ]]; then
    last="$(ls -1dt "$BK_ROOT"/mesh25-* 2>/dev/null | head -1 || true)"
    [[ -z "$last" ]] && { red "No Mesh25 backup found under $BK_ROOT"; exit 1; }
    yel "Restoring from $last"
    if [[ -f "$last/Mesh25" ]]; then sudo install -m755 "$last/Mesh25" "$BIN_DST"; grn "  restored $BIN_DST";
    elif [[ -f "$last/Mesh25.absent" ]]; then sudo rm -f "$BIN_DST"; grn "  removed $BIN_DST (was absent)"; fi
    if [[ -d "$last/modes.d" ]]; then
        for f in "$last/modes.d"/*.json; do [[ -e "$f" ]] && sudo install -m644 "$f" "$MODES_DST/"; done
    fi
    for f in chat-mesh25 chat-mesh25-usb chat-mesh25-bt; do
        [[ -f "$last/removed-$f.json" ]] && { sudo rm -f "$MODES_DST/$f.json"; grn "  removed $f.json (was absent)"; }
    done
    if [[ -f "$last/dashboard-menu.json" ]]; then
        sudo install -m644 "$last/dashboard-menu.json" "/opt/emcomm-tools/conf/dashboard-menu.json"
        grn "  restored dashboard-menu.json"
    fi
    grn "Undo complete. Restart the dashboard (or reboot) to refresh the menu."
    exit 0
fi

# ------------------------------------------------------------- locate bin -----
BIN_SRC="${1:-}"
if [[ -z "$BIN_SRC" ]]; then
    for c in "$HERE/Mesh25" "$HERE/mesh25" \
             "$HERE/../Mesh25-build/Mesh25" "$HERE/../../Mesh25-build/Mesh25"; do
        [[ -f "$c" ]] && { BIN_SRC="$c"; break; }
    done
fi
[[ -z "$BIN_SRC" || ! -f "$BIN_SRC" ]] && {
    red "Mesh25 binary not found."
    echo "  Put the built binary next to this script, or pass its path:"
    echo "    ./install-mesh25.sh ~/LiaisonOS/apps/Mesh25-build/Mesh25"
    exit 1
}

# ------------------------------------------------------------- preflight ------
echo "== Preflight =="
[[ -d "$MODES_DST" ]] || { red "This isn't a LiaisonOS node ($MODES_DST missing)."; exit 1; }
file -b "$BIN_SRC" | grep -q "ELF" || { red "$BIN_SRC is not an ELF binary."; exit 1; }
grn "  binary: $BIN_SRC"

for f in "$HERE"/modes.d/chat-mesh25*.json; do
    python3 -c "import json;json.load(open('$f'))" || { red "Invalid JSON: $f"; exit 1; }
done
grn "  mode defs: JSON valid"

# Runtime deps: flag any shared libs the binary can't resolve (e.g. Qt serialport).
missing="$(ldd "$BIN_SRC" 2>/dev/null | awk '/not found/{print $1}' || true)"
if [[ -n "$missing" ]]; then
    red "  Missing runtime libraries:"; echo "$missing" | sed 's/^/      /'
    yel "  Install them first, e.g.:"
    echo "      sudo apt-get install -y libqt6serialport6 libqt6network6 libqt6widgets6 openssl zlib1g"
    exit 1
fi
grn "  runtime deps: all resolved"

# ------------------------------------------------------------- backup ---------
TS="$(date +%Y%m%d-%H%M%S)"
BK="$BK_ROOT/mesh25-$TS"; mkdir -p "$BK/modes.d"
echo "== Backup -> $BK =="
if [[ -f "$BIN_DST" ]]; then cp -a "$BIN_DST" "$BK/Mesh25"; else : > "$BK/Mesh25.absent"; fi
for f in chat-mesh25 chat-mesh25-usb chat-mesh25-bt; do
    if [[ -f "$MODES_DST/$f.json" ]]; then cp -a "$MODES_DST/$f.json" "$BK/modes.d/"; else : > "$BK/removed-$f.json"; fi
done
grn "  backed up"

# ------------------------------------------------------------- install --------
echo "== Install =="
sudo install -D -m755 "$BIN_SRC" "$BIN_DST"
[[ "$(md5sum < "$BIN_SRC")" == "$(md5sum < "$BIN_DST")" ]] || { red "md5 mismatch on binary!"; exit 1; }
grn "  $BIN_DST"
for f in "$HERE"/modes.d/chat-mesh25*.json; do
    sudo install -D -m644 "$f" "$MODES_DST/$(basename "$f")"
    grn "  $MODES_DST/$(basename "$f")"
done

# Add the "Mesh25" button to the dashboard menu (next to Chattervox). The menu
# is a CURATED list — dropping mode defs isn't enough. Idempotent + backed up.
MENU="/opt/emcomm-tools/conf/dashboard-menu.json"
if [[ -f "$MENU" ]]; then
    cp -a "$MENU" "$BK/dashboard-menu.json"
    tmp="$(mktemp)"
    res="$(python3 - "$MENU" "$tmp" <<'PY'
import json, sys
src, dst = sys.argv[1], sys.argv[2]
d = json.load(open(src))
mesh = {"type": "auto", "label": "Mesh25", "label_abbr": "MESH",
        "strip_icon": "\U0001F578️",
        "map": {"kiss_usb": "chat-mesh25-usb", "bluetooth": "chat-mesh25-bt", "default": "chat-mesh25"}}
groups = d.get("groups", [])
if any(it.get("label") == "Mesh25" for g in groups for it in g.get("items", []) if isinstance(it, dict)):
    print("nochange"); sys.exit(0)
done = False
for g in groups:
    items = g.get("items", [])
    for i, it in enumerate(items):
        if isinstance(it, dict) and it.get("map", {}).get("default") == "chat-chattervox":
            items.insert(i + 1, mesh); done = True; break
    if done: break
if not done and groups:                    # no chattervox anchor → append to first group
    groups[0].setdefault("items", []).append(mesh); done = True
if done:
    json.dump(d, open(dst, "w"), indent=2, ensure_ascii=False)
    print("patched")
else:
    print("noanchor")
PY
)"
    case "$res" in
        patched)  sudo install -m644 "$tmp" "$MENU"; grn "  dashboard menu: Mesh25 button added" ;;
        nochange) yel "  dashboard menu: Mesh25 already present — skipped" ;;
        *)        yel "  dashboard menu: not patched ($res) — add a Mesh25 item by hand" ;;
    esac
    rm -f "$tmp"
fi

# ------------------------------------------------------------- restart svc ----
# Pick up the new mode defs if the supervisor is running.
if systemctl is-active --quiet et-supervisor 2>/dev/null; then
    sudo systemctl restart et-supervisor && grn "  et-supervisor restarted"
fi

grn "
✅ Mesh25 installed."
yel "   Restart the dashboard to see the new button (or reboot):"
echo "       pkill QtDashboard   # the kiosk relaunches it automatically"
echo "   Then tap the  🕸️ Mesh25  button (next to Chattervox)."
echo "   chattervox is untouched — your rollback path."
echo "   Undo:  $0 --undo"
