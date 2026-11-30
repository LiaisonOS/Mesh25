# Mesh25 — plan: slow down by design when the frequency gets busy

Author: Sylvain Deguire (VA2OPS)

Status: steps 1-3 built (measure, outbox + waiting display, self-pacing with fair share);
engine tests `pace` / `pacenorm` pass. Step 4 (several lines per frame) not started.
Thresholds are starting points, to tune from RF stress runs.

## The idea

When many stations rush in and the frequency fills up, every station should
**hold its own lines** until the frequency clears a bit — and speed up again
by itself when traffic goes back to normal. Like voice: you don't key up over
a busy net, you wait for a gap.

No fixed numbers are decided up front. The station measures the channel and
**finds its own pace**, the same way TCP finds the speed of an internet link:
slow down quickly when lines are being lost, speed up gently when they aren't.
The stress tests then tell us whether the result is right.

## 1. Measure the channel (no behavior change yet)

Each station already hears every frame. From that it can tell:

- **How busy the frequency is** — the share of the last minute that someone
  was transmitting, estimated from the size of each frame heard
  (bytes × 8 / 1200 baud + TX delay). Better than counting frames: one long
  signed line takes much more air than a short request.
- **How much is being lost** — the holes it detects per minute (numbered chat
  makes this visible for the first time).
- **How many stations are active** — heard in the last 2 minutes.

From these: three states, with a margin so it doesn't flip back and forth:

| State     | Meaning                                    |
|-----------|--------------------------------------------|
| Normal    | the frequency has room — send at once       |
| Busy      | getting full — wait for a gap               |
| Congested | lines are being lost — slow down hard        |

**First step:** log these values in the stress logs only, and run the stress
scenarios. That gives us the real numbers before anything changes behavior.

## 2. An outbox behind the Send button

Today Send transmits at once. Instead, a line goes into an **outbox**:

- **Normal:** it leaves immediately — exactly like today.
- **Busy / Congested:** it waits for the frequency to be clear for a moment,
  plus a small random delay so stations that were all waiting don't jump in
  at the same instant.
- It gets its number (#67) when it actually goes out, so numbers stay in the
  order they were sent.

What the operator sees:

- The line appears in the chat right away, grayed, with **⏳ waiting** where
  the time goes; it turns normal with the time and #number once sent.
- A short hint under the input box while the frequency is busy:
  *Frequency busy — your line will go out when it clears (2 waiting).*
- A waiting line can be taken back (Esc on the input / right-click).

That feedback is what makes people slow down by reflex — they see the
frequency is full, the same way they hear it on voice.

## 3. Find the pace by itself (slower / faster)

Each station keeps an allowance: how much air it may use per minute.

- **Slower:** when it detects losses, or the frequency is over its target,
  it cuts its allowance in half — fast reaction when it goes wrong.
- **Faster:** every quiet minute without losses it gives itself a bit more,
  up to "send at once" — gentle recovery when it calms down.
- **Fair share:** with more stations active, each one's share of the air is
  smaller, so a station that rushes in doesn't take over the frequency.

Order of priority on a busy frequency: Emergency mesh and QRT first (never
held), then new chat lines, then lost-line recovery (already held back today).

## 4. Fewer bytes per line when it's busy

Each signed line carries a 64-byte signature — often more than the text. When
several lines are waiting in the outbox, they can leave **together in one
frame with one signature**. Two waiting lines in one frame save a full frame
of air. This changes the wire format, so it comes last, and only if the
stress tests show it's worth it.

## 5. Proving it

The stress scenarios and report get two new columns: **time a line waited in
the outbox** and the **state** over the run.

- The flood scenario should show **more lines direct** and fewer lost —
  at the cost of lines waiting longer before they go.
- The realistic net scenario must stay **exactly as today**: nothing waits,
  97–99% delivered.

## Order of work

1. Measure + log (stress runs give us the real numbers).
2. Outbox + waiting display — sends at once in Normal, so no risk.
3. Self-pacing: slower / faster / fair share.
4. Several lines per frame — only if the numbers say it's worth it.
