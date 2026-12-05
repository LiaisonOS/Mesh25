# Mesh25 — 4-station relay-chain test (two relays between sender and target)

Author: Sylvain Deguire (VA2OPS)
Status: planned 2026-12-03, bench (all radios in RF range; topology by drill deaf lists)

## Topology

    A VA2GWM  <->  B VE2GWM  <->  C VA2OPS-2  <->  D VA2OPS-1

The message under test: **A sends a DM to VA2OPS-1 (D)** — it can only arrive
through B, then C. Delivery ACK has to come back D -> C -> B -> A.

SSID trap: C and D share the base call VA2OPS. Deaf lists must name the exact
station (`VA2OPS-1`), never the bare call — `mesh25-chain-setup.sh` does this.

## Setup (once per station, drill builds)

1. `install-mesh25.sh --drill` everywhere (production builds ignore deaf lists).
2. `./mesh25-chain-setup.sh A` on VA2GWM, `B` on VE2GWM, `C` on VA2OPS-2,
   `D` on VA2OPS-1; restart the Mesh25 mode on each.
3. Beacons ON everywhere, then wait 2 beacon cycles before testing.

## Pre-checks (the chain is real before anything is sent)

- Raw viewer (Ctrl+R) on A: frames from VE2GWM only — nothing sourced
  VA2OPS-1 / VA2OPS-2 may be ACCEPTED (they still show in the raw viewer:
  the deaf filter sits in the engine, seeing them on RF is normal).
- Roster on A: B direct; C and D appear via relay (no direct "heard").
- Map on A: C and D placed at their TRUE positions — their grids/positions
  must cross the chain in beacon fields 3/4 + gossip (this is also the
  acceptance test for the grid-propagation feature).
- Network map on A: a LINE A-B-C-D, no shortcut edges.

## The test

1. A: right-click VA2OPS-1 (or Network ▸ Send a message…) → send a short DM.
2. Watch, in order:
   - B's raw viewer: RX from VA2GWM, then its own TX of the relayed copy.
   - C's raw viewer: RX sourced VE2GWM, then its own TX.
   - D: the DM arrives; AX.25 source of the delivering frame = VA2OPS-2.
   - A: delivery status goes ⏳ → ✓ (the ACK made the return trip).
3. Traceroute (Ctrl+T) A → VA2OPS-1: path should show both intermediate hops.
4. Reverse test: D sends a DM to VA2GWM (routing is learned per direction —
   links are one-way by design, the return path is its own test).

## Record / pass criteria

- [ ] DM delivered A→D and status ✓ on A (ACK returned over 2 relays)
- [ ] Reverse DM D→A delivered with ✓
- [ ] Traceroute shows the full path both ways
- [ ] C and D on A's map at true positions (grid propagation over 2 hops)
- [ ] No duplicate copies delivered at D (dup suppression across relays)
- [ ] Time from send to ✓ noted: ______ s (baseline for the routing work)

## If it fails, where to look

- No delivery at all: check the MESH ttl actually allows 3 hops — this is the
  first real >1-relay test; "learned routes" are one-relay deep, so an A→D DM
  must fall through to mesh flood. If ttl is the blocker, that's the finding.
- Delivered but no ✓ on A: the ACK's return path failed — check C and B raw
  viewers for the returning frame; one-way-link logic is the suspect.
- C/D misplaced on A's map: grid propagation (fields 3/4) not crossing the
  second hop — check B's beacon content in A's raw viewer.
- A hears C or D directly (chain leak): deaf list wrong on A — remember the
  VA2OPS base-call trap, entries must carry the SSID.

## Cleanup

`./mesh25-chain-setup.sh --off` on all four + mode restart.
