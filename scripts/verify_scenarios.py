"""Integration verification against a running dashboard and QNX pipeline."""
import json
import time
import urllib.request

BASE = "http://127.0.0.1:8080"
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
