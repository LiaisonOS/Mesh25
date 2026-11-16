# Mesh25 — migration & cut‑over plan (Slice 6)

Mesh25 replaces the QtChattervox + Node `chattervox` + JSON‑bridge stack with a
single native binary. This is a **flag‑day across the 3 laptops**, but we do it
**safely and reversibly**: Mesh25 ships **alongside** chattervox until it's proven
on air, and only then is chattervox removed.

## Status
- Engine (codec/Ed25519/keystore/AX.25/KISS/MeshEngine) — built + validated.
- GUI (`app/`) — ported, syntax‑clean.
- **Mesh25 mode defs added (additive):** `chat-mesh25`, `chat-mesh25-usb`,
  `chat-mesh25-bt` — chattervox modes left untouched, so both are selectable.
- chattervox is **still shipping** and is the rollback path.

## Step 1 — Build (operator)
```bash
cd ~/LiaisonOS/apps/Mesh25 && ./build.sh      # -> ../Mesh25-build/Mesh25
```
Smoke‑test locally against Direwolf:
```bash
~/LiaisonOS/apps/Mesh25-build/Mesh25 --kiss kiss://localhost:8001
```

## Step 2 — Deploy to a node (install the binary + the mode defs)
- Binary → `/usr/local/bin/Mesh25` (same place as QtChattervox).
- Mode defs → `/opt/emcomm-tools/conf/modes.d/chat-mesh25*.json` (already in the
  overlay for the ISO; for an existing install, stage them via the DATA‑key
  `update.sh` `pkg/emcomm/.../modes.d/`).
- Mesh25 has **no runtime deps beyond Qt6 + OpenSSL + zlib** (all already on the
  base) — no Node, no `/opt/chattervox`.

The new modes appear in the mode picker as **Chat (Mesh25)**, **Mesh25 (USB)**,
**Mesh25 (BT)**. They reuse the proven transport pre_start steps
(`kiss-tnc-init` / `rfcomm-bind` / Direwolf) and pass the KISS device to Mesh25
via `--kiss` (no `chattervox-config` needed; callsign comes from `user.json`).

## Step 3 — Bench test (2 laptops + real radios)
Confirm, on air at the bench: chat/DM, mail (direct + **via mesh** + **pinned
relay** + **parking**), beacons + roster/map, Pathfinder. The loopback harness
already proved the logic; this proves the **RF + audio + TNC** path.

## Step 4 — Field test (the 3 laptops)
Car mobile → house antenna → 0.5 W HT, A↔B↔C partial reachability. Mesh mail
relay + ack‑through‑relay + parking on real RF.

## Step 5 — CUT NODE  (EXECUTED 2026-11-15)
Done in the **active overlay** (`~/emcomm-tools/overlays/et-v2-general/overlay/`):
- [x] Deleted chattervox mode defs (`chat-chattervox{,-usb,-bt}.json`).
- [x] Removed the **Chattervox** button from `dashboard-menu.json` (Mesh25 stays).
- [x] Removed `chattervox-config` + `_apply_chattervox_config()` from
      `mode_engine.py` (py-compiles clean).
- [x] Retired the old Flask key app `et-chattervox-keys/` + its `.desktop`
      (Mesh25 manages keys in-app now).
- [x] Removed the Node-chattervox ISO install hook from the **authoritative**
      repo `~/emcomm-tools/scripts/hooks/v2/0187-install-chattervox.hook.chroot`
      (2026-11-16; the 11-15 pass had removed it only from the secondary
      `emcomm-tools-git/iso-builder` tree).

### ISO bake (EXECUTED 2026-11-16)
`~/emcomm-tools` is the authoritative ISO builder (`build-profiles/liaisonos.json`
→ `"overlay":"et-v2-general"`). Qt binaries ship via the overlay's `usr/local/bin`.
- [x] **Mesh25 v1.0 baked in:** built binary copied to
      `overlays/et-v2-general/overlay/usr/local/bin/Mesh25` (beside QtDashboard).
- [x] **SerialPort dep:** added `libqt6serialport6` to
      `scripts/hooks/v2/0186-install-qt6-webengine.hook.chroot` (Mesh25 links
      libQt6SerialPort; nothing pulled it transitively → would fail to launch).

Kept on purpose: `apps/QtChattervox/` source (history), the `~/chattervox` Node
fork (history), `lab/mesh-lab.js` (dev reference).

### Still for the operator (your git/build workflow — not guessed):
- [ ] **Mirror overlays:** `~/emcomm-tools-git/iso-builder/overlays/et-v2-general/`
      is a secondary copy; run `sync-overlay.sh` if it should match the authoritative
      `emcomm-tools` overlay (Mesh25 binary + modes + menu + chattervox removals).
- [ ] Old DATA-key `update/2.4.8/update.sh` still carries `pkg/chattervox/*` (past
      release) — drop it from the next release key.
- [ ] Website/docs (`~/emcomm-tools-git/docs/*`) mention chattervox (FR, you maintain).
- [ ] Commit/push `emcomm-tools` (+ `emcomm-tools-git` if mirrored) once reviewed.

## Rollback
Until Step 5, a station that misbehaves on Mesh25 just picks a **Chat
(chattervox)** mode again — the old stack is untouched and fully functional.

## Keys & identity note
Mesh25 generates a fresh **Ed25519** identity on first run
(`~/.config/liaisonos/mesh25/keystore.txt`). It does **not** reuse the old
chattervox P‑192 keys (different scheme). Operators re‑exchange/trust public keys
once — trivial for a 3‑station net. Signing is optional (degrades to unsigned).
