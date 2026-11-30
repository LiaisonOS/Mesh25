# Mesh25 — 2.4.9 plan: no lost chat, and QRT on close

Status: steps 1–4 implemented (Mesh25 1.1); engine tests pass. Step 5 (field test) pending.

Author: Sylvain Deguire (VA2OPS)

AX.25 UI frames are fire-and-forget: a chat line that is not decoded is gone
and nobody knows. 2.4.9 makes a lost line **visible**, **recovers** it, and
lets a station **sign off** cleanly.

---

## 1. Message numbering (decided)

- Every station numbers its own messages **per room**: CQ-1, CQ-2, CQ-3…
  (and per DM conversation the same way).
- The counter is **saved** (QSettings) — restarting Mesh25 keeps counting.
- It resets to **1 at 00:00:00 UTC**, by the sender's own clock.
- A receiver starts at the **first number it hears** from a station. If the
  first thing it hears is CQ-59, that is its baseline — no request for 1–58.

## 2. What goes on the air

Today a chat line is the bare text. 2.4.9 adds a small header **inside the
signed text**, so the signature also protects the number:

```
\001C\001<origin>|<room>|<MMDD>|<seq>|<text>
  e.g.  \001C\001VA2OPS-2|WX|1122|12|Neige mouillée ici, 15 cm
```

- `origin` in the signed text means **any station can resend the exact
  original frame** (same signature) and the receiver still verifies it
  against the real author — not against whoever relayed it.
- `MMDD` (the sender's UTC date) removes all midnight guesswork: the key of
  a message is origin + room + date + seq.
- Cost: about 20 bytes before compression. A signed line is already ~70
  bytes of overhead; chat text stays within one frame.

New control frames (same `\001X\001` style as the existing PARK/KEYQ ones):

| Frame  | Sent to | Meaning |
|--------|---------|---------|
| `RREQ` | the room | "I'm missing VA2GWM WX 1122 #2,#3" |
| resend | the room | the original signed bytes, unchanged |
| `QRT`  | BEACON  | "I'm going off air" + my last number per room |

## 3. Detecting a gap

Per (origin, room, date) the receiver keeps the highest number seen and the
set of numbers received.

- Receives #1 then #3 → **#2 is missing**.
- A gray line goes into the chat where #2 belongs:
  `⋯ 1 message from VA2GWM missing — requesting…`
- A lost **last** message is caught when that station sends a QRT (it carries
  the last number). Otherwise it is an accepted risk — important traffic
  waits for a QSL, same as voice.

## 4. Recovering it — without flooding 1200 baud

1. Wait a short random delay (2–8 s) after noticing the gap.
2. If during that wait **someone else** asks for the same message, or the
   resend is heard — say nothing.
3. Otherwise send one `RREQ` to the room. One request can list several
   missing numbers.
4. **Who answers:** the author first. If the author hasn't answered in
   ~10 s, any station that holds the message answers instead (again with a
   random delay and "stay quiet if someone else already did").
5. The resend goes to the room, so **everyone** who missed it is filled in
   by one transmission.
6. After **3 tries** the placeholder becomes permanent:
   `VA2GWM WX #2 not received`.

To answer requests, each station keeps today's messages per room (its own
and the ones it heard) as the original frame bytes, in memory, until
00:00 UTC.

## 5. How it looks in the chat

- **Missing:** the gray `⋯ missing — requesting…` line, in place.
- **Arrived late:** the message takes that spot in *italics* with a small
  orange `late` mark (LiaisonOS accent #FFA500).
- **Gave up:** gray `not received` line.
- Position: a late #2 goes right **before that station's #3** — its place in
  the author's own sequence. No dependence on clocks between stations.

The chat history is already a list per room (`m_history`) and the tab is
re-rendered from it, so inserting at a position is a small change.

## 6. QRT on normal close

- On a normal close (window closed, mode stopped) Mesh25 sends a QRT
  **twice**, a few seconds apart, then closes the TNC — after the frames have
  actually left (poll the write, no fixed sleep).
- Everyone who hears it:
  - shows `VA2GWM QRT 14:32` in every room where that station posted;
  - grays that station out in the roster right away;
  - uses the last numbers in the QRT to spot a lost final message and
    request it immediately, while the station is still on the air.
- A crash or a rig problem sends nothing — the beacon timeout still covers
  that case as today.

## 7. Compatibility with 2.4.8.5 — DECIDED: A, flag day

A 2.4.8.5 station shows any unknown chat text as-is. If a 2.4.9 station sends
the new header, a 2.4.8.5 station would display the raw header in its chat.

- **A. Flag day (recommended).** 2.4.9 sends the new format; it still
  *reads* the old format, so it hears 2.4.8.5 stations (without gap
  detection). 2.4.8.5 stations should upgrade to read 2.4.9 chat. Same
  approach as the SSID change.
- **B. Switchable.** A "2.4.8 compatible chat" setting that turns numbering
  off. More code, more to test, and the feature is off exactly where mixed
  nets need it.

## 8. Build order

1. Engine: header encode/decode, verify against `origin`, counter + daily
   reset, store today's frames. Unit test in `test/engine_loop_test.cpp`.
2. Engine: gap tracking, `RREQ` with backoff/suppression, author + third-
   party resend. Loop test with frames dropped on purpose.
3. GUI: placeholder / late / not-received lines, insert at position.
4. QRT: send on close (twice, flushed), receive → room lines + roster gray +
   last-number check.
5. Field test on the 4 laptops with deliberate losses (unplug one radio
   mid-conversation).
