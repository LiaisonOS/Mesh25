# Mesh25 scripted drills

`scenario-weather.json` is a worked scenario: a weather net on the `WX` room,
with a relay through a base station and mail held in a parking mailbox for a
station that is off the air.

Mesh25 runs it directly — there is no separate runner process:

| key | action |
|---|---|
| `Shift+Ctrl+L` | Load scenario… |
| `Shift+Ctrl+R` | Roll (start / cue) |
| `Shift+Ctrl+S` | Stop scenario |

Every station loads the SAME file and executes only the cues addressed to it,
each gated on an engine event that station actually observed. Load on each
station (it shows `ARMED`, nothing is sent), then roll the station that opens
the net; the others fire when they hear their cue.

## Rules the runner enforces

- It cannot compose text. Each cue's action goes verbatim to the engine.
- A cue whose expected event never arrives HALTS the station. Silence is never
  filled with invented traffic.
- Cues marked `"type": "none"` are EXPECTED to time out — a deliberately
  unreachable path, which the script uses to show a direct link failing before
  the same message succeeds through a relay.
- Per-station TX rate limit (`limits.max_tx_per_station_per_minute`).
- The abort phrase (`abort_phrase`, default `STOP NET`) heard on the air halts
  every station that copies it.

## Addresses

Anything that goes on the air must fit AX.25: a 6-character base callsign plus
an optional SSID. Room names are carried in the destination address field, so a
room name longer than 6 characters is silently truncated on the wire and the
receiver's joined-room check then misses it — the traffic vanishes with no
error. `WX`, not `WEATHER`.

A base and a mobile under one callsign are different stations, told apart by
SSID (`VA2OPS-1`, `VA2OPS-2`). Set a station's SSID with `--ssid` or
`MESH25_SSID`; `user.json` keeps the plain callsign that the other LiaisonOS
apps read.
