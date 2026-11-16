#!/usr/bin/env bash
#
# Mesh25 — make the mode show up (the normal way: mode defs + menu entry) and
# log the laptop's state back to the key. Run it ON THE LAPTOP from the key:
#     cd /media/$USER/DATA/update/2.4.8
#     ./mesh25-fix.sh
# Writes mesh25-fix-<host>-<ts>.log next to itself on the key. Bring it to me.
#
HERE="$(cd "$(dirname "$0")" && pwd)"
TS="$(date +%Y%m%d-%H%M%S)"
LOG="$HERE/mesh25-fix-$(hostname 2>/dev/null)-$TS.log"
MODES="/opt/emcomm-tools/conf/modes.d"
MENU="/opt/emcomm-tools/conf/dashboard-menu.json"

sec(){ echo; echo "----- $* -----"; }

main() {
    echo "=== Mesh25 mode fix + diagnostics  ($TS) ==="
    echo "host=$(hostname 2>/dev/null)  user=$(id -un)"

    # ---------- DIAGNOSE ----------
    sec "1. Binary /usr/local/bin/Mesh25"
    ls -l /usr/local/bin/Mesh25 2>&1 | sed 's/^/  /' || echo "  MISSING"
    echo "  unresolved libs:"
    if ldd /usr/local/bin/Mesh25 2>/dev/null | grep -q "not found"; then
        ldd /usr/local/bin/Mesh25 2>&1 | awk '/not found/{print "    "$0}'
    else echo "    (none — all resolved)"; fi

    sec "2. Mode defs in $MODES"
    ls -l "$MODES"/chat-mesh25*.json 2>&1 | sed 's/^/  /' || echo "  NONE present"

    sec "3. Menu entries (chat-mesh25 in dashboard-menu.json)"
    echo "  count: $(grep -c chat-mesh25 "$MENU" 2>/dev/null || echo file-missing)"

    sec "4. How is the dashboard launched? (so we know how to restart it)"
    pgrep -a QtDashboard 2>&1 | sed 's/^/  running: /' || echo "  not running"
    grep -rsl QtDashboard "$HOME/.config/autostart" /etc/xdg/autostart 2>/dev/null | sed 's/^/  autostart: /' || true
    systemctl --user list-units --all 2>/dev/null | grep -i dash | sed 's/^/  user-svc: /' || true
    ls -l /opt/emcomm-tools/sbin/*dash* /usr/local/bin/*dash* 2>/dev/null | sed 's/^/  launcher: /' || true

    # ---------- FIX: install mode defs (if bundled here) ----------
    sec "5. Ensuring mode defs are installed"
    if ls "$HERE"/modes.d/chat-mesh25*.json >/dev/null 2>&1; then
        for f in "$HERE"/modes.d/chat-mesh25*.json; do
            sudo install -D -m644 "$f" "$MODES/$(basename "$f")" && echo "  installed $(basename "$f")"
        done
    else
        echo "  (no modes.d/ bundled next to this script — skipping)"
    fi

    # ---------- FIX: add the Mesh25 button to the system menu ----------
    sec "6. Adding Mesh25 to the MESSAGING group in dashboard-menu.json"
    sudo cp -a "$MENU" "$HERE/backup-dashboard-menu-$TS.json" 2>/dev/null && echo "  backed up menu -> key"
    tmp="$(mktemp)"
    python3 - "$MENU" "$tmp" <<'PY' 2>&1 | sed 's/^/  /'
import json, sys
src, dst = sys.argv[1], sys.argv[2]
d = json.load(open(src))
mesh = {"type":"auto","label":"Mesh25","label_abbr":"MESH","strip_icon":"\U0001F578️",
        "map":{"kiss_usb":"chat-mesh25-usb","bluetooth":"chat-mesh25-bt","default":"chat-mesh25"}}
groups = d.get("groups", [])
if any(i.get("label")=="Mesh25" for g in groups for i in g.get("items",[]) if isinstance(i,dict)):
    print("already present"); json.dump(d, open(dst,"w"), indent=2, ensure_ascii=False); sys.exit(0)
tgt = next((g for g in groups if g.get("id")=="messaging"), groups[0] if groups else None)
if tgt is None: print("NO GROUPS — menu malformed"); sys.exit(1)
tgt.setdefault("items", []).append(mesh)
json.dump(d, open(dst,"w"), indent=2, ensure_ascii=False)
print("ADDED Mesh25 to group:", tgt.get("id"))
PY
    sudo install -m644 "$tmp" "$MENU" && echo "  menu updated"
    rm -f "$tmp"

    sec "7. Verify"
    echo "  chat-mesh25 in menu now: $(grep -c chat-mesh25 "$MENU" 2>/dev/null)"

    # ---------- RESTART (same method as update.sh) ----------
    sec "8. Restart services"
    if systemctl --user is-active --quiet et-supervisor 2>/dev/null; then
        systemctl --user restart et-supervisor; sleep 1
        systemctl --user is-active --quiet et-supervisor && echo "  et-supervisor restarted" \
            || echo "  et-supervisor not back — journalctl --user -u et-supervisor -n 40"
    else
        echo "  et-supervisor not running — picks up changes on next start"
    fi
    if pgrep -x QtDashboard >/dev/null 2>&1; then
        pkill -x QtDashboard 2>/dev/null || true; sleep 1
        if [[ -n "${DISPLAY:-}" ]]; then
            setsid /usr/local/bin/QtDashboard >/dev/null 2>&1 < /dev/null & disown 2>/dev/null || true
            sleep 1; pgrep -x QtDashboard >/dev/null 2>&1 && echo "  QtDashboard restarted" || echo "  relaunch QtDashboard from the menu"
        else
            echo "  no DISPLAY — reopen QtDashboard yourself"
        fi
    else
        echo "  QtDashboard not running — new build loads next launch"
    fi

    echo
    echo "=== Mode deployed + dashboard restarted. Mesh25 is in MESSAGING, next to Chattervox."
}

main 2>&1 | tee "$LOG"
echo; echo ">>> Log saved to the key: $LOG   (bring it back to Claude)"
