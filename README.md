# Mesh25

A native **C++/Qt** ham-radio mesh messaging station for LiaisonOS — the all‑C++
successor to QtChattervox. No Node.js, no `chattervox` engine, no `QProcess`
bridge: one self‑contained binary that owns its wire format end to end.

Author: Sylvain Deguire (VA2OPS)

## Why a clean rewrite
QtChattervox worked by driving the Node `chattervox` engine over a JSON bridge,
purely to preserve on‑air interop with other chattervox stations. **We don't need
that interop** — LiaisonOS controls its whole fleet (a flag‑day upgrade). Dropping
it lets us:

- Use **modern crypto** — Ed25519 (fast, deterministic, 64‑byte sigs / 32‑byte
  keys) instead of chattervox's legacy P‑192 ECDSA.
- Own a **clean, versioned packet format** instead of matching `7A 39`.
- Ship **one binary** — no Node runtime, no bridge process, no respawn plumbing,
  faster startup, simpler deploy.
- Keep a **single C++ codebase** that's easy to extend.

What we keep (because it's radio standard, not chattervox): **KISS + AX.25** as the
TNC/RF transport (adapted from QtAprsBeacon's `KissTx`), and our own
**control‑char app protocol** (`MESH`/`MAIL`/`PARK`/beacons/pathfinder), which was
already transport‑agnostic.

## Wire format (Mesh25 Packet)
Carried in the info field of an AX.25 UI frame:

```
[0] 0x4D 'M'      magic
[1] 0x35 '5'      magic
[2] 0x01          version
[3] flags         bit0 = compressed (raw DEFLATE), bit1 = signed
if signed: [1 byte sig length][signature]      (Ed25519 = 64 bytes)
payload:   DEFLATE(message) if compressed, else raw UTF-8 message
```

The signature covers the **plaintext** message, so verification is independent of
compression. Compression is applied only when it actually shrinks the message.

## Crypto
Ed25519 via OpenSSL 3 EVP (`prime` not needed — native Ed25519). Keys stored as
hex. Each station generates its own identity; public keys are exchanged/trusted
like before. Signing is optional (degrades to unsigned, flagged in the UI).

## Engine layout
Pure C++ (no Qt, g++-unit-testable):
- `engine/Hex.h`        — hex <-> bytes
- `engine/Crypto.*`     — Ed25519 keygen / sign / verify (OpenSSL 3)
- `engine/Compression.*`— raw DEFLATE (zlib)
- `engine/Packet.*`     — Mesh25 frame assemble/disassemble
- `engine/Keystore.*`   — identity + trusted-peer keys, sign-by-callsign, verify
- `engine/Ax25.*`       — AX.25 UI frame encode/decode
- `engine/KissFraming.*`— KISS wrap + stateful split-frame-safe RX decoder

Qt (operator-built):
- `engine/KissTnc.*`    — TCP ("kiss://host:port") or serial KISS transport
- `engine/MeshEngine.*` — (next) the "bridge brain" ported to C++ (mesh/mail/
                          parking/beacons/pathfinder/heard-table), emitting Qt
                          signals the GUI consumes

## Validation
`test/codec_test.cpp` (+ `test/build-test.sh`) is a standalone, no-Qt check of the
codec + crypto: keygen, sign/verify, tamper + wrong-key rejection, signed/compressed
round-trips, control-char payloads, corrupt-frame safety. **All passing.**

```
./test/build-test.sh      # needs g++, libssl-dev, zlib1g-dev
```

## Roadmap (slices)
1. **Codec + Ed25519** — ✅ done + validated.
2. **Keystore** — ✅ done + validated (line-based store, sign-by-callsign, trust).
3. **AX.25 / KISS transport** — ✅ done. Pure-C++ `Ax25` + `KissFraming` validated
   (incl. split-frame RX + byte-stuffing); Qt `KissTnc` (TCP/serial) written.
4. **MeshEngine** — ✅ done + validated. Faithful C++/Qt port of the Node bridge
   brain: rooms/DM, mail (+mesh/pinned-relay/parking), Tier-3 meshcore (routing,
   jitter+overhear-cancel, ack-through-relay, weighted relay, quiet-hold-off + TX
   budget + Emergency lane), adaptive/GPS-slotted beacons, Pathfinder, heard-table.
   In-process protocol: `command(QVariantMap)` in, `engineEvent(type, QVariantMap)`
   out — same shapes as the old JSON bridge. **Validated** by `test/engine_loop_test`
   (+ `test/build-loop.sh`): a Qt loopback — in-process TCP hub (chain A↔B↔C) with
   three real MeshEngine+KissTnc stations. Modes mail/via/chat/park ALL PASS,
   exercising the whole native stack with no radios.
5. **GUI** — ✅ written + syntax-clean. QtChattervox UI carried into `app/`
   (tabs/rooms/mail/map/roster/parking/persistence), `QProcess` bridge swapped for
   the in-process engine: `MeshEngine::engineEvent` → `onEngineEvent` →
   `handleEvent` (fed via `QJsonObject::fromVariantMap`, so the whole event body
   is unchanged), and every command send → `engineCommand(cmd.toVariantMap())`.
   `initBackend()` reads the callsign from `user.json`, builds Keystore+KissTnc+
   MeshEngine, opens the TNC (`MESH25_KISS` env, default Direwolf TCP). Build:
   `./build.sh` (qmake6 `Mesh25.pro`). Operator-built.
6. **Integrate + cut Node** — ✅ additive integration done: Mesh25 mode defs
   (`chat-mesh25`, `chat-mesh25-usb`, `chat-mesh25-bt`) added to the overlay
   alongside chattervox; Mesh25 takes `--kiss`/`--baud` so the mode chain sets the
   transport (no `chattervox-config`, no `mode_engine` change). The actual
   **removal of chattervox is deferred** until Mesh25 passes the on-air field test
   — see `MIGRATION.md` for the full build → deploy → test → cut-over checklist +
   rollback. chattervox stays shipping and is the rollback path.

Note: `KissTnc` + `MeshEngine` need `QT += network serialport` in the eventual `.pro`.

### A C++ gotcha baked into the engine
Control-char sentinels use **octal** escapes (`\001`, `\002`), not hex: `"\x01B1"`
would greedily parse `B` as a hex digit into one wrong character. Octal escapes
are fixed-length, so `"\001B1\001"` is correct.

The GUI is ~90% reusable because it already consumes a clean event stream; the real
work is the engine beneath it.

## License

Mesh25 is released under the **MIT License** — see [`LICENSE`](LICENSE).

Copyright © 2026 Sylvain Deguire (VA2OPS), for the LiaisonOS project.

It links Qt 6 (LGPL v3), OpenSSL (Apache 2.0) and zlib, and was inspired by
**ChatterVox** by Brannon Dorsey (MIT). See
[`THIRD-PARTY-NOTICES.md`](THIRD-PARTY-NOTICES.md) for details and credits.
