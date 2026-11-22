#!/usr/bin/env bash
#
# Author  : Sylvain Deguire (VA2OPS)
# Purpose : LiaisonOS 2.4.8 — ONE command to update a node from 2.4.7.
#           Runs, in order:
#             1) update.sh                     core 2.4.8 (Mesh25, TH-D72/TM-D750
#                                              radios, QtDashboard, mode_engine)
#             2) install-potacat.sh            POTACAT (POTA logger)
#             3) update-persistence-mesh25.sh  persistence for Mesh25 + POTACAT
#
# Each step is backup-safe on its own. Step 1 is critical (stops on failure);
# steps 2-3 warn but keep going.
#
# Usage : bash update-2.4.8-all.sh          # full update
#         bash update-2.4.8-all.sh --undo   # roll back POTACAT + persistence
#                                           # (core: see the manifest printed by update.sh)
#
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"

G='\033[1;32m'; R='\033[1;31m'; Y='\033[1;33m'; C='\033[1;36m'; B='\033[1m'; D='\033[0m'
step(){ echo; echo -e "${C}════════ $* ════════${D}"; }
ok(){ echo -e "${G}[ok]${D}  $*"; }
warn(){ echo -e "${Y}[warn]${D} $*"; }
err(){ echo -e "${R}[err]${D} $*" >&2; }

# ───────────────────────────── undo ──────────────────────────────────────────
if [[ "${1:-}" == "--undo" ]]; then
    step "Undo — POTACAT + persistence"
    [[ -f "$HERE/install-potacat.sh" ]]           && bash "$HERE/install-potacat.sh" --undo || warn "potacat undo skipped"
    [[ -f "$HERE/update-persistence-mesh25.sh" ]] && bash "$HERE/update-persistence-mesh25.sh" --undo || warn "persistence undo skipped"
    warn "Core (update.sh) rollback: use the manifest it printed under ~/.cache/liaisonos/backups/258-*"
    exit 0
fi

echo -e "${B}LiaisonOS 2.4.8 — full node update (2.4.7 → 2.4.8)${D}"

# ── 1. core (critical) ────────────────────────────────────────────────────────
step "1/3  Core 2.4.8  (update.sh)"
if bash "$HERE/update.sh"; then ok "core installed"
else err "update.sh FAILED — stopping (fix this before continuing)"; exit 1; fi

# ── 2. POTACAT ────────────────────────────────────────────────────────────────
step "2/3  POTACAT  (install-potacat.sh)"
if bash "$HERE/install-potacat.sh"; then ok "POTACAT installed"
else warn "POTACAT install had problems — check output above (not fatal)"; fi

# ── 3. persistence ────────────────────────────────────────────────────────────
step "3/3  Persistence  (update-persistence-mesh25.sh)"
if bash "$HERE/update-persistence-mesh25.sh"; then ok "persistence updated"
else warn "persistence update had problems — check output above (not fatal)"; fi

step "Done — node is on 2.4.8"
cat <<EOF

  Next:
    • Reboot, or relaunch the dashboard, to pick up the changes.
    • Launch Mesh25 once (generates your Ed25519 identity).
    • Launch POTACAT once (creates ~/.config/potacat) so your next backup keeps it.

  Roll back POTACAT + persistence:  bash update-2.4.8-all.sh --undo
EOF
ok "all steps complete"
