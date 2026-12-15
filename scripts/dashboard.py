"""Local-only standard-library QNX telemetry dashboard; one guest scenario at a time."""
import argparse
from collections import deque
from datetime import datetime, timezone
import json
import os
import shutil
from pathlib import Path
import subprocess
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = Path(__file__).resolve().parent.parent
SSH = None
OPTIONS = []


def configure_ssh(host, port):
    global SSH, OPTIONS
    SSH = shutil.which("ssh")
    if not SSH and os.name == "nt" and os.environ.get("SystemRoot"):
        fallback = Path(os.environ["SystemRoot"]) / "System32/OpenSSH/ssh.exe"
        if fallback.is_file():
            SSH = str(fallback)
    if not SSH:
        raise RuntimeError("ssh not found. Install OpenSSH or add ssh to PATH.")
    normalized = SSH.replace("\\", "/").lower()
    null = "/dev/null" if os.name != "nt" or any(x in normalized for x in ("msys", "cygwin", "/usr/bin/")) else "NUL"
    OPTIONS = ["-F", null, "-c", "aes128-ctr", "-o", "MACs=hmac-sha2-256",
               "-o", "StrictHostKeyChecking=no", "-o", f"UserKnownHostsFile={null}",
               "-o", "BatchMode=yes", "-o", "ConnectTimeout=30", "-p", str(port), f"root@{host}"]
    state.update(target_host=host, target_port=port)
SCENARIOS = {"idle": (0, "none"), "stress": (4, "none"),
             "malformed": (0, "malformed"), "dropout": (0, "dropout")}
lock = threading.Lock()
state = {"running": False, "scenario": "idle", "error": None, "summary": None}
rows = deque(maxlen=1000)


def capture(scenario, samples):
    stress, fault = SCENARIOS[scenario]
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S%fZ")
    output = ROOT / "output"
    output.mkdir(exist_ok=True)
    try:
        with (output / f"demo-{stamp}-{scenario}.jsonl").open("w", encoding="utf-8") as log, \
             (output / f"demo-{stamp}-{scenario}.stderr").open("w", encoding="utf-8") as errors:
            with subprocess.Popen([SSH, *OPTIONS, f"/tmp/sensor_sim --samples {samples} --stress {stress} --fault {fault}"],
                                  stdout=subprocess.PIPE, stderr=errors, text=True) as process:
                for line in process.stdout:
                    log.write(line)
                    log.flush()
                    row = json.loads(line)
                    with lock:
                        rows.append(row)
                        if row.get("event") == "summary":
                            state["summary"] = row
                if process.wait():
                    raise RuntimeError(f"Guest scenario failed; inspect output/demo-{stamp}-{scenario}.stderr")
                with lock:
                    if not state["summary"] or not state["summary"].get("stats_ok"):
                        raise RuntimeError("Missing or failed guest counter verification")
    except Exception as exc:
        with lock:
            state["error"] = str(exc)
    finally:
        with lock:
            state["running"] = False


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def respond(self, status, body, kind="application/json"):
        data = body.encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", kind + "; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        if self.path == "/":
            self.respond(200, (ROOT / "scripts/dashboard.html").read_text(encoding="utf-8"), "text/html")
        elif self.path == "/api/state":
            with lock:
                data = dict(state, rows=list(rows))
            self.respond(200, json.dumps(data))
        else:
            self.respond(404, '{}')

    def do_POST(self):
        # Only same-origin JSON requests may start fixed, allowlisted scenarios.
        origin = self.headers.get("Origin")
        if origin and origin != f"http://127.0.0.1:{self.server.server_port}":
            return self.respond(403, '{}')
        if self.path != "/api/run" or self.headers.get("Content-Type") != "application/json":
            return self.respond(400, '{}')
        try:
            length = int(self.headers.get("Content-Length", "0"))
            if not 0 < length <= 1024:
                raise ValueError()
            request = json.loads(self.rfile.read(length))
            scenario, samples = request["scenario"], request.get("samples", 200)
            if scenario not in SCENARIOS or type(samples) is not int or not 1 <= samples <= 2000:
                raise ValueError()
        except (ValueError, KeyError, TypeError):
            return self.respond(400, '{}')
        with lock:
            if state["running"]:
                return self.respond(409, '{"error":"Scenario already running"}')
            rows.clear()
            state.update(running=True, scenario=scenario, error=None, summary=None)
        threading.Thread(target=capture, args=(scenario, samples), daemon=True).start()
        self.respond(202, '{"started":true}')


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument("--target-host", default=os.environ.get("AEGIS_TARGET_HOST", "127.0.0.1"))
    parser.add_argument("--target-port", type=int, default=os.environ.get("AEGIS_TARGET_PORT", "2222"))
    args = parser.parse_args()
    if not 1 <= args.target_port <= 65535 or not 1 <= args.port <= 65535:
        parser.error("Ports must be between 1 and 65535")
    configure_ssh(args.target_host, args.target_port)
    server = ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    print(f"AEGIS-CAN dashboard: http://127.0.0.1:{args.port}", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
