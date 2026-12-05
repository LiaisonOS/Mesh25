# Mesh25 — plan: the cluster (two rigs, two bands, ONE station)

Author: Sylvain Deguire (VA2OPS)

Status: BUILT + bench CORE PROVEN (2026-12-04, VA2OPS on the 4-instance
bench): link up both sides, roster merge (check 1 ✓), lines crossing both
ways via VA2OPS-1 (check 2 ✓, after the base64-vs-QVariant fix), and the
own-line echo — "who ever the seat im in, I see it all". Check 3 ✓ too:
cross-band DMs both directions, ACK riding back over the bridge (✓ at the
sender). Check 4 (battery change) ✓ after four fixes — recovery now flows and
recovered lines slot into their numbered place (clusterRx computes `late`
instead of hardcoding false; + stream persistence survives the restart;
+ the dedup window shrunk to 10 s and no longer self-refreshes; + the cluster
answers resend requests for rooms it never joined). Remaining: 5 (two
clusters, no loop), 6 (stand-down); then the real VHF+UHF rigs.
Engine: cluster-rx/cluster-roster commands, cluster-heard/cluster-roster-out/
cluster-bridged events, the 2-minute same-bytes window, bridge-mode
processing, own-line "tx" echo + shared seq counter. App: peer role +
outgoing self-healing link in RemoteHead (protocol test: 29 checks pass,
peer link included), Station ▸ Cluster… dialog. Bench kit: test/kiss-air.py
+ test/bench-cluster.sh (4 instances, one PC, via MESH25_INSTANCE).
Decisions from PLAN-socket-protocol.md hold: one SSID, full merge,
bridge-dedup, crossing the cluster costs one hop.

## The idea

Two Mesh25 instances — one on the VHF rig, one on the UHF rig — joined over
the LAN into ONE station. Every station is visible on both, every message
flows across. 10 stations on VHF + 5 on UHF = one 15-station mesh, and the
bridge between the halves costs no air time at all.

## The key insight: the relay machinery already exists

Mesh25's room relay already does the hard part. When a station passes a line
on, it transmits the **original frame byte-identical** (`m_held` →
`m_tnc->send(myAddr(), room, originalInfo)`): the Ed25519 signature stays
valid because the signed payload is untouched, the author stays the author
(the origin lives inside the chat header), and receivers see the line came
*via* the relay because the AX.25 source is the relay's address.

**The cluster is that same relay, with one difference: the trigger.** A room
relay fires when the beacons say a station can't hear the author. The cluster
relay fires when the frame arrived over the peer link from the other band.
Everything else — exact-frame TX, pacing through `pacedAttempt`, the TX
budget, overhear-cancellation — is reused, not rebuilt:

- **Signatures survive** (frame bytes verbatim).
- **One hop, automatically**: receivers see "via VA2OPS-1", route learning
  records the link through the cluster, TTL accounting is ordinary relay
  accounting. Decision 4 of the socket plan falls out for free.
- **Congestion-safe**: a bridged TX waits for a quiet channel and spends TX
  budget like any relay — the bridge can't flood a band.
- **Stand-down works**: if the UHF side hears the same line from someone
  else before its planned TX, the planned bridge copy is cancelled —
  `m_roomRelayAt` already implements exactly this.

## Identity

Both instances run the **same callsign-SSID** (the decided default). The
peer handshake carries the address and each side refuses a peer whose
address differs from its own — a cluster is one station or it is a
misconfiguration. (Two-SSID stays possible later as an explicit option;
nothing in this plan depends on it.)

Both instances beacon independently on their own band, as the same station.

## What crosses the bridge

- **Traffic: everything** — room lines, DMs, ACKs, resend requests and
  answers. (The decided "full merge".)
- **Beacons: never as frames.** Re-transmitting VHF beacons on UHF would
  double the beacon load on both bands for nothing. The roster merges the
  compatible way instead: each instance feeds the other its heard table
  (calls + grids) over the peer link, and the receiving instance lists those
  stations in its **own** beacon's fields 2/3/4 — neighbours, neighbour
  grids, gossip. Other stations need nothing new: to them the cluster is
  simply a station that hears a lot of people. All 15 stations appear on
  every map through machinery that already shipped.
- **Scope for the first bench pass**: chat rooms, DMs + ACKs, gap recovery,
  roster/beacon merge. Mesh-routed messages, mail and key gossip cross the
  bridge in a second pass (2b), once the bench shows how the first four
  behave — their envelopes have their own relay rules (TTL, forward timers)
  that deserve observation before we wire them.

## Dedup and loops — the one rule

**The bridge never relays a frame it has already handled, in either
direction.** Concretely, each instance keeps a seen-set of frame-byte hashes
(10-minute window):

- a frame received FROM the peer is never sent back to the peer (obvious
  half), and its hash is recorded before it is transmitted on air;
- a frame heard ON AIR whose hash is in the set is not forwarded to the
  peer (that's our own bridge TX coming back, or a second cluster bridging
  the same two bands — the forever-loop case, killed here).

Below that, the engine's existing per-type dedup keeps working untouched:
chat lines by `origin|room|day|seq` (`m_streams.got`), mesh ids
(`m_seenMeshIds`), mail ids (`m_seenMailIds`).

**ACK rule**: only the instance that received a DM off-air ACKs it. A frame
arriving over the peer link is processed in "bridge mode": the engine learns
from it (roster, grids, held frames for gap recovery) and schedules its TX,
but never auto-answers it (no ACK, no key-serve, no recovery request). The
UHF instance holding VHF frames in `m_held` is a feature: a UHF station that
missed a line asks on UHF, and the cluster answers from the held copy
without touching VHF.

## The wire (peer role on the phase-1 port)

Same listener, same token machinery, `"role":"peer"` in the hello (the
phase-1 server already reserves it). The operator sets it up on ONE side
(Station ▸ Cluster…): peer address + port + that station's token; that side
connects out and reconnects on loss. Hello additionally carries our address;
mismatch → readable refuse ("cluster peers must share one address").

After the welcome, three message types each way:

| Type     | Carries                                                      |
|----------|--------------------------------------------------------------|
| `heard`  | one off-air frame: src, dst, AX.25 path, info bytes (base64) |
| `roster` | my band's heard table: calls, grids, last-heard ages         |
| `ping`   | keep-alive (already answered by phase 1)                     |

`heard` is sent for every frame received off-air (post deaf-list, post
dedup) AND for every frame this instance itself transmits that the other
band should carry (our own lines). It is never sent for beacons.

## Where the code goes (engine/app split preserved)

- **Engine** (testable, no networking): a `cluster-rx` command (the GUI hands
  it a peer frame; the engine dedups, learns in bridge mode, and plans the
  on-air TX through the existing paced path) and a `cluster-heard` event
  (emitted for every off-air frame worth bridging, with the raw info). Plus
  a cluster-neighbour table (calls+grids from `roster`) consulted by
  `sendBeacon` fields 2/3/4 and by `routeTo`.
- **App**: transport glue only — RemoteHead accepts `role:"peer"` and gains
  an outgoing peer-client mode; MainWindow forwards `cluster-heard` events
  to the peer and peer `heard`/`roster` messages into engine commands; a
  Station ▸ Cluster… dialog (peer address/port/token, link state, counters:
  bridged VHF→UHF / UHF→VHF).

## Bench before any RF (one PC, no radios)

A tiny "air" simulator: `test/kiss-air.py`, a KISS-over-TCP hub where every
frame from one connection is repeated to the others on the same port — one
listening port per band. Then, all on the dev PC:

```
band V: kiss-air port 8101   band U: kiss-air port 8102
  station A  --kiss kiss://localhost:8101   (plain station, "VHF")
  cluster V  --kiss kiss://localhost:8101 \
  cluster U  --kiss kiss://localhost:8102 / same SSID, peered over 25250
  station C  --kiss kiss://localhost:8102   (plain station, "UHF")
```

Acceptance checks, in order:

1. A's beacon → C's roster and map show A (beacon merge, no bridged beacon
   frames on band U — verify with the raw viewer).
2. A sends a room line → C receives it once, shown "via VA2OPS-1",
   signature verified; the reverse direction too.
3. A DM A→C: delivered, ACKed once, ✓ at A. Kill the ACK path once to see
   the resend ride the bridge correctly.
4. Gap recovery: drop a line on band U (deaf-list a moment), C asks on U,
   the cluster answers from its held copy — nothing new on band V.
5. Loop test: a SECOND cluster pair bridging the same two bands — traffic
   still single-copy per band (the hash rule holding).
6. Stand-down: two stations on band U, one already relayed the line — the
   cluster's planned copy cancels.

Only after all six: the real VHF+UHF pair on the bench rigs.

## Open items (decide during the bench, not before)

- Does a bridged room line count against the cluster's own chat TX budget or
  the relay budget? (Start: relay/recovery budget, like room relay.)
- `roster` push cadence (start: on change, debounced 2 s, full table).
- Mesh/mail/keys crossing (phase 2b) — observe the envelopes first.
- The cluster and the remote head sharing one port and token: fine for the
  bench; decide before the field whether a peer deserves its own token.
