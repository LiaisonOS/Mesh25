# Mesh25 — Route learning & direct routing

Author: Sylvain Deguire (VA2OPS)

Status: design agreed 2026-11-26 (discussion after studying MeshCore).
Step 1 coded 2026-11-26 (loopback test `routes` passes) — awaiting VA2OPS build
+ on-air check. Target: after 2.5.

## Why

Mesh25 already relays everything: every station is client + relay, a mesh
message or mail floods with a TTL, each relay appends itself to the packet's
`path`, loops are blocked, relays jitter, a copy heard first cancels ours, a
station that heard the destination recently goes sooner, a pinned relay goes
first. Pathfinder answers "who has heard X".

The gap: the `path` written on every packet is **never remembered**. Every
message and every ACK floods again. On 1200 bd VHF or HF that is the
expensive part. MeshCore's answer — flood once, learn the path, then route
directly — fits Mesh25 well.

## Decisions (VA2OPS, 2026-11-26)

- **One KISS port.** No gateway/two-radio code in Mesh25.
- **Digipeaters stay outside LiaisonOS.** Two kinds, both just radios or
  stations doing their job:
  - same frequency: a stronger/better-placed station repeats a weak HT further;
  - cross-band, e.g. a Kenwood TM-D750's built-in digipeater: repeats what it
    hears on one band to another — **one way**, no PC.
- **Beacon neighbour list: the 5 most recent** stations heard directly.

## Design rule: links can be one-way

A cross-band digipeater repeats UHF→VHF but not back; a strong station hears
a weak HT that may not hear it. So:

- a learned path is a path **from A to B only**; it is never assumed to work
  B→A;
- a reverse path is trusted only once an ACK actually came back over it;
- in beacon neighbour lists, "X heard Y" is one direction; a link counts as
  two-way only when both list each other (or traffic proved both directions).

## 1. Learn from what is already on the air (no extra airtime)

Route table, per destination (full address, SSID included):

| field | meaning |
|---|---|
| path | the relay chain to use (`R1,R2`), empty = direct |
| hops | path length |
| learnedFrom | delivered / ack / overheard / beacon / probe |
| lastOk | last time a message over it was ACKed |
| okCount / failCount | reliability |
| age | expires after ROUTE_TTL (e.g. 2 h), refreshed by use |

Sources:
1. **A message delivered to us** carries its full path: we learn the route
   *from* that sender to us — useful to others, and a *candidate* reverse
   route (not trusted until an ACK goes back over it, see rule above).
2. **The ACK carries the forward path home** ("path return", as MeshCore):
   the original sender learns sender→dest, confirmed.
3. **Every relayed or overheard mesh packet** shows a chain (origin, path,
   relayed-by): bystanders learn "origin reaches me via …".
4. **AX.25 digipeated frames**: a frame whose AX.25 path has used hops (`*`)
   came through those digipeaters — record them as part of the link
   (origin → DIGI* → me), one-way.

## 2. Use the routes: direct routing with flood fallback

- To a destination with a fresh, trusted route: send with `path` = that chain
  and a **DIRECT** flag. Only the stations listed relay, in order; everyone
  else stays silent (no jitter, no flood) but still uses the copy for
  learning and overhear-cancel.
- No ACK within ROUTE_ACK_TIMEOUT (scaled by hops and channel load): count a
  failure, mark the route stale, resend as today's flood — which learns a
  fresh path.
- Emergency lane keeps flooding (reach matters more than airtime).

Wire format: the MESH frame already has id/ttl/prio/origin/dest/path. Add a
mode letter (F = flood as today, D = direct) — flag day like the 2.4.9 chat
change, or a backward-compatible extra field old stations ignore (preferred;
to verify against the parser).

## 3. Use quiet airtime to learn ahead

- **Neighbour list in beacons**: the 5 most recent stations heard *directly*
  (no relay, no digi), each with an age bucket (≤5 / ≤15 / ≤60 min).
  One beacon round = a 2-hop map at every station; combining gives multi-hop
  candidates without probing. ~8–10 bytes per neighbour.
- **Targeted probe, only when quiet**: if the channel is idle (load under a
  threshold) and a station that matters has no fresh route — mail parked for
  it, a recent contact — send ONE Pathfinder probe that returns the full path.
  Bounded by the existing TX budget, spread over the existing beacon slots,
  never two at once, never to stations nobody uses.
- **Ageing**: routes expire; probes refresh only what is used.

## 4. Digipeaters (outside LiaisonOS)

The only Mesh25 change: an optional **digipeater path** setting (AX.25 via,
e.g. `WIDE1-1` or a digi's callsign), empty by default, put in the AX.25
header of what we send. A radio's built-in digipeater only repeats frames
naming it or its alias, so without this setting it ignores Mesh25.

Receive side: digipeated copies arrive with used hops — same message id, so
the existing duplicate handling covers them; the used hops feed learning (1.4).

## 5. Make it visible

On the Mesh25 map (offline tiles, grids already there): learned links (one-way
arrows, two-way lines), coloured by age; the route to a selected station.
Useful in a drill — you watch the network form.

## Step 1 as built (2026-11-26)

- **Flag day accepted** (VA2OPS: everyone on the net runs the new version), so
  the ACK path return moved INTO step 1: the mesh delivery ACK and the mail-
  over-mesh ACK now carry the path the message took (`<id><SEP><relays>`).
- **Directed link table** in MeshEngine (`FROM>TO`, last seen, count; 2 h TTL):
  every frame heard (source -> us), every mesh chain (origin -> relays -> us,
  learned before duplicate drop), every ACK path (us -> relays -> dest).
- **Routes**: Dijkstra over fresh links; a link seen in its direction costs 2
  (confirmed), the reverse of a link only seen the other way costs 3
  (assumed). Each route is marked confirmed / assumed.
- Why "assumed" exists: in a line A-B-C, A can never hear B->C and C can never
  hear B->A; only the ACK path tells the sender. The far end's reply route
  stays assumed until step 2 confirms it (a DIRECT send ACKed over it) — the
  flood fallback keeps correctness from depending on the assumption.
- Nothing routes differently yet: messages still flood exactly as before.
- GUI: Network ▸ Learned routes… (routes + links, refreshed every 5 s while open).
- DM tabs reached through a relay (Pathfinder / relayed message), both sides:
  replies go through that relay; each DM line says "direct" or "via X". The
  tab goes back to direct ONLY when the link us -> them is confirmed —
  hearing them directly proves only them -> us (one-way case, field-found
  2026-11-27: one HT heard the other, not the reverse).
- Engine command `routes` -> event `routes` {me, links[], routes[]}.

## DM delivery: ACK + resend (2026-11-27, VA2OPS field request)

- Every DM line (numbered chat to a station) is ACKed by the receiver:
  `\001DACK\001<to><SEP><room as addressed><SEP><day><SEP><n,n,...>`,
  gathered 400 ms so lines of one frame share one ACK; a duplicate is ACKed
  again (our first ACK may have been lost).
- No ACK in 25 s (+20 s through a relay, stretched up to 3x when the channel
  is busy): the SAME line (same number, same signed frame) is resent, up to
  3 times; then `dm-failed` ("not delivered"). Lines that shared a frame are
  resent together, as one frame.
- DM through a relay = the same numbered, signed DM line sent TO the relay,
  which forwards the exact frame (author's signature stays valid, gap
  detection works). The ACK goes back the same way, through the relay.
  The old unnumbered RLY/RMSG relay message is no longer used by the GUI.
- GUI: each DM line sent shows ⏳ → ✓ delivered / ↻ resent n/3 / ✗ not
  delivered; received DM lines say "direct" or "via X".
- Tests: dmack, dmretry, dmackdup, dmfail, dmrelay.

## Bench round 2 (2026-11-27, VA2OPS on air, 2 roof stations + 2 HTs)

- Room relay for a hidden station: a room line heard directly from its author
  is passed on (exact frame) when a recent beacon shows a station that hears us
  but not the author; random 1.5-5 s pause, a copy heard first cancels (one
  copy). Tests roomrelay / roomnorelay / roomrelay2.
- Beacons: neighbour lists feed route learning; an early beacon (5-20 s, max one
  per 2 min) when a new station is heard. Drill build: automatic beacons are
  off only while a scenario is armed/running or a stress test is on; with
  nothing loaded (bench, deaf list) the Beacon menu applies as in production.
- Pathfinder answers: random 0.5-4 s + pacing (two answers collided); a call
  without SSID matches any SSID. Test pathfinder2.
- Network map: second-hop stations (from neighbours' beacons), violet, "via X";
  grid-less ones pinned beside their relay. Roster opens a relay branch that
  hides a station.
- Messaging: right-click a station > Message… (or double-click) opens its
  room; each DM picks its way (direct confirmed > the talk's relay > learned
  one-relay route > beacon parent > direct if heard > mesh flood). Network >
  Send a message… = one window (station + text). Send URGENT unchanged (flood).
- Keys over the mesh: re-fetch goes direct if heard, else to a relay (it
  answers from its store or fetches and passes it on), else net-wide for that
  one key. Tests keymesh / keymesh2.
- Drill deaf list (mesh25-deaf.sh) for bench topology.

## Build order

1. Route table + learning from delivered messages, ACK path return and
   overheard packets (1.1–1.3). Shown in a debug view.
2. Direct routing + flood fallback (2).
3. Digipeater path setting + digi-hop learning (4, 1.4).
4. Beacon neighbour list (3).
5. Quiet-time targeted probes (3).
6. Map view (5).

## Tests

The existing loopback (`test/engine_loop_test`, in-process hub, real
MeshEngine + KissTnc stations) extended:
- chain A↔B↔C: first mail floods, second goes DIRECT via B, D stays silent;
- one-way link (hub drops C→B): A learns A→C, C does NOT use the reverse;
- route failure: B removed → no ACK → flood fallback → new path learned;
- digipeated frame with used hops: deduped, digi recorded in the link;
- quiet-time probe fires only under the load threshold and within budget.

## Ideas from Meshtastic (2026-11-27, VA2OPS: no station roles — Mesh25 targets 50 W fixed stations)

- **Implicit hop ACK**: a DM sent through a relay is confirmed hop by hop when
  the sender hears the relay pass the exact line on (↪ at X); not heard in
  12 s (×load) → resent early instead of waiting for the end-to-end ACK.
  Tests dmrelay, dmhoplost.
- **Relay order by position** (Meshtastic uses SNR; we use beacon grids): of the
  stations that would pass a room line or mesh frame on, the one farthest from
  the sender goes first (2 s apart for room relay, 800 ms for mesh), the others
  stand down on hearing its copy. Unranked (no grid) stations wait behind.
  A planned room relay stands down only on a copy from ANOTHER station.
  Tests relayorder, relayorder2.
- **Traceroute** (Network ▸ Traceroute…, Ctrl+T, roster right-click): a mesh
  request; the target answers with the path it came by, the answer's own path
  is the way back. `\002TRQ\002<id>` / `\002TRP\002<id><SEP><forward>`;
  events trace-sent / trace-answered / trace-result / trace-timeout (90 s).
  Tests trace, tracelost.
- **Range test** (Network ▸ Range test…): numbered pings to RANGE with the
  sender's position (GPS or grid), `\001RT\001run SEP n SEP of SEP pos`; each
  station lists heard/of per run with distance, CSV in
  ~/.local/share/liaisonos/mesh25/rangetest.csv. Test range.
- **Route health**: a DM not delivered blames one hop (direct: us→them; via a
  relay heard passing it on: relay→them; else us→relay). 2 failures → the link
  is left out of routes until seen working again (any frame proving it, or a
  delivered DM). The GUI drops a talk's relay that uses a down hop. Learned
  routes ▸ Health column. Test routehealth.
