"""Integration verification against a running dashboard and QNX pipeline."""
import json
import argparse
import os
import time
import urllib.request

parser = argparse.ArgumentParser(description="Verify a running dashboard and its configured QNX SSH target")
parser.add_argument("--port", type=int, default=8080, help="Local dashboard HTTP port")
parser.add_argument("--target-host", default=os.environ.get("AEGIS_TARGET_HOST", "127.0.0.1"))
parser.add_argument("--target-port", type=int, default=os.environ.get("AEGIS_TARGET_PORT", "2222"))
args = parser.parse_args()
if not 1 <= args.port <= 65535 or not 1 <= args.target_port <= 65535:
    parser.error("Ports must be between 1 and 65535")
BASE = f"http://127.0.0.1:{args.port}"
config = json.load(urllib.request.urlopen(BASE + "/api/state", timeout=10))
if (config.get("target_host"), config.get("target_port")) != (args.target_host, args.target_port):
    parser.error("Dashboard SSH target differs from requested target; restart dashboard with matching --target-host/--target-port")
for scenario in ("idle", "stress", "malformed", "dropout"):
    request = urllib.request.Request(
        BASE + "/api/run", data=json.dumps({"scenario": scenario, "samples": 200}).encode(),
        headers={"Content-Type": "application/json"})
    assert urllib.request.urlopen(request, timeout=10).status == 202
    deadline = time.monotonic() + 120
    while time.monotonic() < deadline:
        state = json.load(urllib.request.urlopen(BASE + "/api/state", timeout=10))
        if not state["running"]:
            break
        time.sleep(0.2)
    assert not state["running"] and not state["error"], state
    assert state["summary"]["stats_ok"], state
    samples = [r for r in state["rows"] if r["event"] == "sample"]
    watchdog = [r for r in state["rows"] if r["event"] == "watchdog"]
    assert all(r["dropped"] == 0 and r["watchdog_tripped"] == 0 for r in samples)
    assert all(r["brake_pct"] == (100 if r["dist_cm"] < 1200 and r["speed_kmh"] > 20 else 0) for r in samples)
    if scenario == "dropout":
        trips = [r for r in watchdog if r["watchdog_tripped"]]
        assert trips and all(r["brake_pct"] == 50 and r["watchdog_age_ms"] >= 150 for r in trips)
        assert watchdog[-1]["watchdog_tripped"] == 0
        assert watchdog[-1]["watchdog_trips"] - watchdog[0]["watchdog_trips"] >= 5
        assert state["summary"]["failsafe_frames"] >= 5
    if scenario == "malformed":
        assert state["summary"]["rejected"] == 20
    values = sorted(r["lat_us"] for r in samples)
    print(json.dumps({"scenario": scenario, "n": len(values), "min_us": values[0],
                      "mean_us": sum(values)/len(values), "p95_us": values[(len(values)*95+99)//100-1],
                      "max_us": values[-1], "summary": state["summary"]}), flush=True)
