# Mesh25 Desktop — plan: WX room (weather alerts on the net)

Author: Sylvain Deguire (VA2OPS)

Status: BUILT 2026-12-12 (app/WxService.{h,cpp} + MainWindow wiring +
Mesh25.pro, syntax-OK), awaiting desktop rebuild + bench test. As built:
Network ▸ "WX alerts…" dialog; severity floor added (All / Medium+ / High
only); jitter hold-off 10-40 s per callsign; ENDED only for alerts our own
feed has SEEN active (a tag heard from a station watching another region is
never "ended" by us), and never off a failed or language-switched cycle;
default watch list ships with Montréal (EC QC s0000635).

## The idea

A room, WX, that the net reads more than it writes. One desktop station (the
one with internet) runs the WX service: it polls Environment Canada and
NOAA/NWS for active weather ALERTS over a configured watch list, strips them
down for packet, and posts them into the WX room as ordinary chat lines.
Every other station just joins WX with the normal + Room button — nothing to
install, nothing to update.

Alerts only to start with (forecasts later, maybe on request). Desktop only;
Android reads the room like any other.

## Why it drops in cleanly

The engine already does everything the hard way:

- A room is just a destination: the GUI sends {type:"tx", to:"WX", text},
  MeshEngine::command() queues it through the outbox, pacing, LBT and the
  congestion machinery. WX traffic self-throttles on a busy frequency like
  any chat.
- Posts become NUMBERED room lines (origin|WX|day|seq), signed — so a station
  that missed alert #3 gap-recovers it automatically. For SAR weather this is
  the killer feature: the net heals its own alert history.
- ENGINE UNTOUCHED. All new code lives in app/ (desktop GUI layer), so the
  Android plain-copy engine is unaffected and backward compatibility is total.

The feed plumbing is already written and field-proven in the LinBPQ BBS app
(field-scripts/2.5/bbs-node/wx.py): EC citypage XML warnings/event parsing,
NWS api.weather.gov/alerts/active?point=lat,lon, the hf_optimize() text
shrinker (MAX/MIN, 3-letter weekdays), E/F language handling. The C++ port is
a translation job, not research.

## New piece: app/WxService.{h,cpp}

QObject owned by MainWindow. QNetworkAccessManager (same pattern as
engine/TileFetcher). Off by default.

1. Watch list: wx.json in the app config dir (same shape as the BBS
   cities.json — the two providers are just entry types):
   - EC entry:  { "name": "Shawinigan", "prov": "QC", "code": "s0000633" }
   - NWS entry: { "name": "Plattsburgh NY", "lat": 44.69, "lon": -73.45 }
   Ships with a small default (operator's region); editable in the dialog.

2. Poll loop: QTimer, default 10 min (configurable 5–60). Each cycle:
   - EC: for each site, find the latest citypage XML (walk the hour dirs back
     up to 4 h, exactly like wx.py), read .//warnings/event.
   - NWS: one alerts/active?point= call per point, read features[].properties.
   - Build the set of ACTIVE alerts.

3. Dedup / diff — airtime is only spent on CHANGE, and the channel itself is
   the source of truth (RECEIVED alerts suppress, not just our own log):

   a. Alert identity. Every alert reduces to a canonical key:
      - NWS: the stable properties.id (language-free, same on every station).
      - EC citypage events have no id: key = site-region + type + priority +
        hash(description). IMPORTANT: the same EC warning text covers every
        site in a region — dedupe ACROSS the watch list, or three sites post
        the same storm three times.
      The key is hashed to a short on-air tag, 6 hex chars (24 bits — no
      realistic collision in a day's alerts).

   b. The tag RIDES IN THE LINE:  WX#3fa2c1 [EC QC] AVERT PLUIE ...
      So the identity of every alert on the air is readable by anyone.

   c. On-air suppression (the core rule): WxService also LISTENS to the WX
      room. Any received line starting WX#<tag> — from any station — marks
      that tag posted, exactly as if we had sent it ourselves. Two
      internet-connected stations serving WX therefore never duplicate: the
      first one heard wins, the other goes quiet for that alert.
      - On enable, seed the posted-set from today's WX room history already
        in the chat store (lines heard before the service was turned on, and
        lines gap-recovered later, count the same — handleChat delivers them
        through the same event).
      - Jittered hold-off before any post: a new alert waits a per-callsign
        random 10–40 s before entering the outbox, listening the whole time.
        Two serving stations discover the same alert in the same poll minute;
        the jitter makes one win and the other hear it and stand down (same
        idea as the LBT jitter, one layer up).

   d. Persisted posted-set (wx-state.json: tag -> when, pruned after 48 h):
      a restart must not re-spam the channel.

   e. New alert -> post. Description changed -> new key/tag -> posts as
      update. Alert gone from the feed -> one short ENDED line carrying the
      SAME tag (WX#3fa2c1 ENDED ...), suppressed the same way on-air.

   f. Honest limitation, documented: EC keys hash the description text, so
      an English-serving and a French-serving station would not recognize
      each other's EC alerts (NWS ids match regardless of language). Fine
      for now — one net, one language; noted for a later normalization.

4. Strip-down for packet TX:
   - One line per alert, target <= 180 chars so line + chat header fits one
     frame (engine BUNDLE_MAX_INFO 250, a weak TNC may set less; the engine
     splits/bundles anyway, this just keeps one alert = one frame usually).
   - Format:  WX#3fa2c1 [EC QC] AVERT PLUIE (high): 40-60 mm d'ici MAR soir
              WX#8b01d4 [NWS NY] Winter Storm Warning (Severe): 8-12 in thru WED
              WX#3fa2c1 ENDED: AVERT PLUIE
   - Port hf_optimize(): Maximum/Minimum -> MAX/MIN (+ drop French "de"),
     weekday names -> 3 letters, collapse whitespace. Then hard-cap with "..".
   - Severity-sort, cap per cycle (default 5 lines) — a storm outbreak must
     not flood the channel; the rest go next cycle.

5. Posting: through the normal GUI send path for the WX room, so lines are
   numbered, signed, echoed locally and appear in the operator's own WX tab
   exactly like typed chat. Enabling the service auto-joins WX (same path as
   + Room).

6. LOUD failures (hard rule):
   - Fetch/parse errors never retry silently in a loop: the poll just waits
     for the next cycle, and the WX dialog shows "last poll FAILED hh:mm:
     <reason>" plus a status-bar note after 3 consecutive failures.
   - No internet is a normal state for a field station: the dialog says so,
     nothing is posted, nothing is queued up to burst later.
   - TNC link down at post time: skip, diff again next cycle (the posted-set
     only records what actually left).

## UI

Tools menu -> "WX alerts…" dialog:
- Enable switch (default OFF), language E/F, poll interval.
- Watch-list table (add/remove EC site / NWS point) backed by wx.json.
- Status: last poll time + result, active alerts now, lines posted today.
- "Poll now" button (manual cycle, respects the same diff — safe to press).
- Inputs styled per the dark-theme rule (border #888, focus #FFA500).

QSettings keys: wx/enabled, wx/lang, wx/pollMin, wx/maxPerCycle.

## Airtime contract

Steady state on a quiet day = ZERO transmissions (no change, no post). A new
warning costs one frame, ON THE WHOLE NET — no matter how many stations serve
WX, the tag + on-air suppression means exactly one copy flies and everyone
else stands down. Worst case is bounded by maxPerCycle per poll. All of it
rides the outbox/congestion machinery, so on a busy net WX yields like
everyone else.

## Later (out of scope now)

- Forecasts on request ("WX? Shawinigan" command answered into the room).
- Periodic re-announce of long-running alerts (every N hours) for stations
  that joined late — gap recovery already covers same-day joiners.
- Android serving (phone has internet; same service ported into Station).
- CAP ATOM battleboard feeds for EC region-level coverage instead of
  per-site citypage polling.
