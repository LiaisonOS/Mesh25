# Mesh25 — "How loud do I arrive?" (audio level from Direwolf)

Author: Sylvain Deguire (VA2OPS)

Status: idea agreed 2026-11-30 (VA2OPS: "if Direwolf can help us, it's awesome").
Steps 1-2 BUILT 2026-11-30 (VA2OPS: "I want to be able to help other stations
for now"): app/AudioLevels.{h,cpp} follows Direwolf's stdout log
(~/.local/share/emcomm-tools/logs/direwolf.log, "CALL audio level = N(m/s)"
per decoded frame - every frame, not only APRS) in kiss:// (Direwolf) mode;
Network > Audio levels... window (double-click = prepared "your audio arrives
here at N" line in that station's talk) + roster shows 🔊N. Steps 3-4 (beacon
report back, "My audio") still to do.

## Why

On FM (VHF/UHF 1200 bd packet) the power meter says nothing about the audio:
FM is full power as soon as it keys up. What matters is the deviation — too
low and others decode poorly, too high and the tones distort. Today operators
set their soundcard output in alsamixer by looking at the power meter (only
valid on SSB/HF, where ALC is the right reference) or by guessing.

Every Direwolf station already measures, for each frame it decodes, how loud
the sender arrives: `audio level = 48(24/13)` (overall, then mark/space).
Around 40-60 is right; the stations on a net should be in the same range.
Mesh25 can turn that into a per-station indicator, and send it back, so each
operator sees how they arrive at the others — no CAT, any FM rig.

## Where the data is (Direwolf modes, already today)

- Direwolf is started with `-l ~/.local/share/emcomm-tools`: it writes a daily
  CSV there (`YYYY-MM-DD.log`) with, per decoded frame, the source callsign and
  a `level` column like `48(24/13)`.
- Its stdout (with the `audio level = ...` lines) is also saved by the
  supervisor to `~/.local/share/emcomm-tools/logs/direwolf.log`.
- Not available over KISS. Not available at all on radios with a built-in
  KISS TNC (TH-D72, TH-D75): only Direwolf (soundcard) stations measure it.

## What to build

1. Mesh25 (Direwolf mode only) follows the daily CSV as it grows, and keeps,
   per station heard directly, the last few levels (match on the source
   callsign/SSID of the frame).
2. Roster / network map: next to each station, "arrives here at 48" with a
   colour: too low / OK / too high (thresholds to tune on the air).
3. Beacons carry a short report of what this station measures from its
   neighbours (e.g. `VA2OPS-1:48,VE2GWM:31`), so each station learns how IT
   arrives at the others — the useful number when adjusting alsamixer.
4. A small "My audio" view: how I arrive at each station that reported me,
   with the advice "most stations hear you at 30: raise your output a little".

## Notes / limits

- The level depends on the receiving radio's audio output too: compare
  against the other stations heard by the same receiver, not absolute values.
- HF / SSB: ALC remains the right reference; this is for FM packet.
- Optional later: a rig with CAT (Hamlib STRENGTH) gives the S-meter in dB
  relative to S9 — a real RF strength, read when a frame is received.
- Beacon format change = coordinate with the flag-day rule (old stations must
  ignore the extra field).
