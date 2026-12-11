#!/usr/bin/env python3
"""Web server of the demo. Python standard library only.

    python3 demo/server.py [port]        then open http://localhost:8080

It does two things:
  GET /                 sends the web page (the three files of demo/web)
  GET /api/run?...      runs the C++ program once and sends back the JSON it printed
"""

import json
import os
import subprocess
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

ROOT = Path(__file__).resolve().parent.parent
WEB = ROOT / "demo" / "web"
BINARY = ROOT / "build" / "release" / "examples" / "demo_pipeline"
BUILD_HELP = "run: cmake --preset release && cmake --build --preset release -j"
TIMEOUT_SECONDS = 60

# The only files that are ever sent. A path such as /../secret is simply not in this table.
PAGES = {
    "/": ("index.html", "text/html; charset=utf-8"),
    "/app.js": ("app.js", "text/javascript; charset=utf-8"),
    "/style.css": ("style.css", "text/css; charset=utf-8"),
}

# The only accepted parameters, and the only accepted values of each one.
ALLOWED = {
    "scenario": {"log", "chain", "fanout", "diamond", "cycle"},
    "workers": {"1", "2", "4", "8"},
    "fail": {"0", "1"},
}

# What the page needs from the C++ program, and the type of each field.
REQUIRED = {"scenario": str, "validation": dict, "nodes": list, "edges": list,
            "hardware_threads": int}
# Only if the graph was accepted.
REQUIRED_AFTER_RUN = {"workers": int, "topological_order": list, "events": list, "timing": dict,
                      "checks": dict, "critical_path": dict, "trace_complete": bool}

# One run at a time: two runs at once would slow each other down and give wrong times.
run_lock = threading.Lock()


class ApiError(Exception):
    """A problem that the web page shows to the user."""

    def __init__(self, status, message):
        super().__init__(message)
        self.status = status


def check_parameters(query):
    """Returns the parameters as a dictionary, or raises ApiError 400."""
    given = parse_qs(query, keep_blank_values=True)
    unknown = set(given) - set(ALLOWED)
    if unknown:
        raise ApiError(400, "unknown parameter")
    values = {}
    for name, allowed in ALLOWED.items():
        if len(given.get(name, [])) != 1 or given[name][0] not in allowed:
            raise ApiError(400, f"'{name}' must be one of: {', '.join(sorted(allowed))}")
        values[name] = given[name][0]
    return values


def cpu_info():
    """CPU name and number of physical cores, from Linux. Empty if they cannot be read."""
    info = {}
    try:
        for line in Path("/proc/cpuinfo").read_text().splitlines():
            key, _, value = line.partition(":")
            if key.strip() == "model name":
                info["cpu_name"] = value.strip()
            elif key.strip() == "cpu cores":
                info["cpu_cores"] = int(value)
    except (OSError, ValueError):
        pass
    return info


def is_run(data):
    """Does this JSON have the fields that the page reads?"""
    def has(fields):
        return all(isinstance(data.get(name), kind) for name, kind in fields.items())

    if not isinstance(data, dict) or not has(REQUIRED):
        return False
    accepted = data["validation"].get("ok")
    return accepted is False or (accepted is True and has(REQUIRED_AFTER_RUN))


def run_backend(values):
    """Runs the C++ program and returns its JSON as a dictionary, or raises ApiError."""
    if not BINARY.is_file() or not os.access(BINARY, os.X_OK):
        raise ApiError(503, f"C++ binary not built — {BUILD_HELP}")
    # A list of arguments, never a shell command. Every value was checked against ALLOWED.
    command = [str(BINARY), "--json", values["scenario"], values["workers"], values["fail"]]
    try:
        with run_lock:
            done = subprocess.run(command, capture_output=True, text=True,
                                  timeout=TIMEOUT_SECONDS, check=False)
    except subprocess.TimeoutExpired as error:
        raise ApiError(504, f"the C++ program took more than {TIMEOUT_SECONDS} s") from error
    except OSError as error:
        raise ApiError(503, f"cannot start the C++ program ({error.strerror}) — "
                            f"{BUILD_HELP}") from error
    if done.returncode != 0:
        lines = done.stderr.strip().splitlines() or [f"exit code {done.returncode}"]
        raise ApiError(500, f"the C++ program failed: {lines[0]} — if it is out of date, "
                            f"{BUILD_HELP}")
    try:
        data = json.loads(done.stdout)
    except ValueError as error:
        raise ApiError(500, f"the C++ program did not print JSON — {BUILD_HELP}") from error
    if not is_run(data):
        raise ApiError(500, f"the C++ program printed unexpected JSON — if it is out of date, "
                            f"{BUILD_HELP}")
    data.update(cpu_info())
    return data


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        url = urlsplit(self.path)
        if url.path == "/api/run":
            try:
                self.send_json(200, run_backend(check_parameters(url.query)))
            except ApiError as error:
                self.send_json(error.status, {"error": str(error)})
        elif url.path in PAGES:
            name, content_type = PAGES[url.path]
            try:
                self.send(200, content_type, (WEB / name).read_bytes())
            except OSError:
                self.send_json(500, {"error": f"cannot read demo/web/{name}"})
        else:
            self.send_json(404, {"error": "not found"})

    def send_json(self, status, data):
        self.send(status, "application/json", json.dumps(data).encode())

    def send(self, status, content_type, body):
        try:
            self.send_response(status)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Content-Type-Options", "nosniff")
            self.end_headers()
            self.wfile.write(body)
        except ConnectionError:
            pass  # The browser closed the page before the answer was ready.


def main():
    port = sys.argv[1] if len(sys.argv) > 1 else "8080"
    if not port.isdecimal() or not 1 <= int(port) <= 65535:
        sys.exit("Usage: python3 demo/server.py [port]")
    try:
        # 127.0.0.1: only this computer can connect.
        server = ThreadingHTTPServer(("127.0.0.1", int(port)), Handler)
    except OSError as error:
        sys.exit(f"Cannot use port {port} ({error.strerror}). Try: python3 demo/server.py 8081")
    if not BINARY.is_file():
        print(f"Warning: C++ binary not built — {BUILD_HELP}")
    print(f"DAG Task Executor demo: http://localhost:{port}   (Ctrl+C to stop)", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print()


if __name__ == "__main__":
    main()
