# Mesh25 — plan: APRS interop (hear and talk to APRS stations on the same frequency)

Author: Sylvain Deguire (VA2OPS)

Status: steps 0-3 BUILT 2026-12-11; bench-proven: messages BOTH directions
and OUR ack to the HT. Still open: the HT's ack of our message (Reply-Ack
dialect parsing + loud unmatched-ack line built, awaiting retest). Two frame
fixes were required and are LOAD-BEARING: source C-bit 0x60 (proper command
frame, Ax25.cpp) and a WIDE1-1 hop on every APRS TX including acks (the D75
refused pathless frames). APRS guests draw as YELLOW mesh pins (the diamond
was dropped as clutter); hover/info boxes name the system. Step 4 (APRS
position TX) not started; bulletin TX (BLN1..9, unnumbered, no retry) also
pending. Reference implementation: BlueMap
(~/src/Bluemap, SampleApps/WpfApplication/APRS.cs + Services/MicEEncoder.cs
+ MicE-SAR-APRS-Encoding.md) — the APRS decoding there is proven on air with
real Kenwood HTs and is re-implemented in C++ here, not linked.

## The idea

Mesh25 and APRS are both AX.25 UI frames over KISS. A Mesh25 station on
146.xxx already RECEIVES every APRS packet an HT (TH-D75, D74, TM-D750…)
sends on that frequency — the engine just throws them away today, in
`MeshEngine::onFrame`: `Packet::disassemble` fails on a non-Mesh25 info
field and the catch block returns ("not a Mesh25 packet / corrupt — ignore").

So APRS RX costs no new hardware, no second port, no extra airtime: it is
an `else` branch on a frame we already decoded at the AX.25 level. An
operator with only an APRS HT in the pocket becomes visible on the Mesh25
map, and can even exchange messages with the net. OFF by default — an
operator switch ("APRS interop") turns it on.

## What the frame gives us (already decoded)

`onFrame(source, dest, path, info)` — source and dest with SSID, the digi
path, and the raw info field. That is everything APRS needs:

- **Mic-E** (what Kenwood HTs send by default): latitude, message code and
  N/S/E/W/long-offset bits live in the DESTINATION callsign letters;
  longitude, speed and course in the first info bytes; symbol + status text
  after. BlueMap: `DecodeAPRSLocationMICE`, `ExtractCallsignMICE`,
  `ExtractMicEStatusText`. DTI: info[0] in {0x60 '`', 0x27 '\''}.
- **Standard positions**: DTI '!' '=' '/' '@', fixed-width DDMM.mmN/DDDMM.mmW
  (plus the compressed Base-91 variant), symbol table/code, comment.
- **Messages**: DTI ':' — `:ADDRESSEE:text{id`. Directed messages get an
  auto-ACK (`:CALLSIGN :ack{id`); bulletins (BLN*) and group (GRP*) do not.
  BlueMap: `ProcessAPRSMessage` + `GenerateAcknowledgment` +
  `GenerateAPRSMessage`.
- **Status / objects / telemetry**: DTI '>' ';' 'T' — phase 2+; show raw
  text, decode objects later if the field asks for it.

## Step 0 — fence the heard-list (bug fix, do first, no APRS code yet)

`onFrame` runs `m_heard.insert(source)` and `nudgeBeacon(source)` BEFORE the
Mesh25 parse. An APRS HT on frequency therefore already enters the heard
list, the beacon neighbour fields, the room-relay picks and the route
gossip — but it can never relay a Mesh25 line. Move the heard/nudge
bookkeeping AFTER `Packet::disassemble` succeeds, so only real Mesh25
stations shape routing. (`noteAir` stays where it is: APRS airtime is real
channel load and must keep counting.) This is correct with or without the
APRS feature and ships first.

## Step 1 — engine RX: decode and events (new engine/Aprs.cpp + Aprs.h)

Pure functions, no state: `bool looksAprs(dest, info)`,
`AprsPos decodePosition(source, dest, info)` (Mic-E + standard + compressed),
`AprsMsg decodeMessage(info)`. Ported from BlueMap with its test vectors
(TestBothPacketTypes carries real captured packets) as unit checks.

In `onFrame`'s catch branch: if APRS interop is on and `looksAprs`, decode
and emit events — never feed `processMessage`:

- `aprs-pos`  {call, lat, lon, symbol, comment, course, speed, miceStatus}
- `aprs-msg`  {from, to, text, id, bulletin}
- `aprs-raw`  {call, dti, text} — anything heard but not decoded

APRS stations live in their OWN table (`m_aprsHeard`), never in `m_heard`,
never in beacons, never in routes. New engine command
`{"type":"aprs","on":true/false}` persists the switch.

## Step 2 — desktop UI: the APRS tab + map pins

- **Tab appears on first APRS packet heard** (exactly like a DM tab opens on
  first message): "APRS" tab in the main window. Inside: the heard list
  (call, last position, last heard, status text) and the message exchange.
  Nothing APRS shows anywhere before the first packet — zero clutter for
  nets with no APRS around. Closing the tab hides it until the next packet.
- **Map**: APRS stations draw on NetMapWindow/the Map window with a visibly
  different pin (open diamond, APRS yellow) so nobody mistakes an APRS HT
  for a Mesh25 station: no key, no verification, no routes through it.
  Trails record for them exactly like any station with a position — the
  existing recordTrails already keys on call.
- The station list/graph does NOT show APRS stations (they are not mesh
  nodes); only the map and the APRS tab do.

## Step 3 — messages both ways

- RX: directed `:VA2OPS-7 :text{05` → show in the APRS tab, auto-ACK over
  the air (BlueMap's GenerateAcknowledgment logic; TX dest = the tocall,
  see below). Bulletins show, no ACK.
- TX: reply box in the APRS tab → `:CALLSIGN :text{id` with retry until
  ack (APRS convention: ~3 tries, 30 s apart). Plain text on the air —
  APRS has no signatures; the tab says so ("unsigned APRS traffic").
- Tocall: Mesh25 needs its own experimental destination, `APZM25`
  (APZ = experimental per the APRS spec). HTs display us by source call
  anyway.

## Step 4 (optional, later) — be seen by the HTs: APRS position TX

The reverse direction: when enabled, every Nth Mesh25 beacon is followed by
one standard APRS position packet (`!DDMM.mmN/DDDMM.mmWsymbol comment`, or
Mic-E via the BlueMap MicEEncoder port) so a D75 screen shows the Mesh25
stations. Costs airtime — default off, its own switch, and the congestion
pacing applies. This is also what makes a mixed SAR net work: command post
on Mesh25, searchers with bare HTs, everybody on one map.

## Feasibility verdict

- RX positions + tab: EASY — the frame is already in our hands; the decode
  is ~400 lines of C++ with BlueMap as the proven reference.
- Auto-ACK + messages: MODERATE — TX framing is trivial (rawSend with a
  custom dest), the care is in retry/ack bookkeeping and in never letting
  APRS traffic into the signed Mesh25 paths.
- Mic-E correctness: the fiddly part (ambiguity digits, custom/standard
  message codes) — mitigated by porting BlueMap's tested decoder and its
  captured test packets verbatim.
- Risks: heard-list pollution (fixed by step 0); airtime (RX costs none;
  TX phases default off and paced); operator confusion (distinct pin +
  "unsigned" labeling).

## Build order

0. Heard-list fence (ships alone, fixes a live bug).
1. engine/Aprs.{h,cpp} decode + events + switch, with unit test vectors.
2. APRS tab + map pins (desktop).
3. Messages + auto-ACK.
4. APRS position TX (later, own switch).
Android gets the same engine copy; its UI tab comes after the desktop one
proves itself.
