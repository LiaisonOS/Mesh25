#!/usr/bin/env bash
#
# bench-cluster.sh - the PLAN-cluster.md bench on ONE PC, no radios:
# two fake bands (kiss-air hubs), the cluster pair (same SSID, one per band)
# and two plain stations. Each instance keeps its own settings and history
# (MESH25_INSTANCE), so tokens and ports never collide.
# Author : Sylvain Deguire (VA2OPS)
#
# Usage:  ./bench-cluster.sh [path-to-Mesh25-binary]
#
# Then, by hand (once per bench setup):
#   1. window "clusterV": Station > Remote access... -> enable, note the token
#   2. window "clusterU": Station > Cluster... -> 127.0.0.1, 25250, that token,
#      check "Join as a cluster"  ->  both windows report: Cluster link up
#   3. run the acceptance checks from PLAN-cluster.md (beacons with Ctrl+B)
#
set -e
cd "$(dirname "$0")"
BIN="${1:-$HOME/LiaisonOS/apps/Mesh25-build/Mesh25}"
[ -x "$BIN" ] || { echo "Mesh25 binary not found: $BIN (build it first)"; exit 1; }

./kiss-air.py 8101 & AIR1=$!
./kiss-air.py 8102 & AIR2=$!
sleep_pid=""
trap 'kill $AIR1 $AIR2 2>/dev/null' EXIT

# Band V: the cluster's VHF half + plain station A.
MESH25_INSTANCE=clusterV "$BIN" --kiss kiss://localhost:8101 --ssid 1 &
MESH25_INSTANCE=stationA "$BIN" --kiss kiss://localhost:8101 --ssid 3 &
# Band U: the cluster's UHF half (SAME SSID as clusterV) + plain station C.
MESH25_INSTANCE=clusterU "$BIN" --kiss kiss://localhost:8102 --ssid 1 &
MESH25_INSTANCE=stationC "$BIN" --kiss kiss://localhost:8102 --ssid 4 &

echo
echo "4 stations up: clusterV + stationA on band 8101, clusterU + stationC on 8102."
echo "Wire the cluster by hand (see the header), then run the 6 checks."
echo "Ctrl+C here closes both bands (the Mesh25 windows close on their own X)."
wait $AIR1 $AIR2
