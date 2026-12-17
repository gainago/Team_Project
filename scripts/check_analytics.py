#!/usr/bin/env python3
"""Check Compose's internal HTTP APIs against the same examples used by GoogleTest.

Run from the repository root after scripts/smoke_api.py and evaluator/report.py.
COMPOSE_PROJECT_NAME can select an isolated deployment.
"""

import json
from pathlib import Path
import subprocess


def curl(url, payload=None):
    cmd = ["docker", "compose", "-f", "deploy/docker-compose.yml", "exec", "-T",
           "app", "curl", "--max-time", "8", "-sS", "-w", "\\n%{http_code}"]
    if payload is not None:
        cmd.extend(["-H", "Content-Type: application/json", "--data-binary", "@-"])
    output = subprocess.run([*cmd, url], input=json.dumps(payload) if payload else "",
                            text=True, capture_output=True, check=True, timeout=30)
    text, status = output.stdout.rsplit("\n", 1)
    return int(status), text


def check_services():
    cases = json.loads(Path("tests/analytics_cases.json").read_text(encoding="utf-8"))
    for name, port in (("flow", 8081), ("quality", 8082)):
        url = f"http://{name}:{port}/v1/{name}"
        for case in cases[name]:
            status, body = curl(url, case["input"])
            if status != 200 or json.loads(body) != case["expected"]:
                raise RuntimeError(f"{name}: {case['name']}: unexpected {status} {body}")
            print(f"{name}: {case['name']} OK")
        invalid = dict(cases[name][0]["input"], entity_id=42)
        if curl(url, invalid)[0] != 400:
            raise RuntimeError(f"{name} must reject extra fields")
        if curl(url, {"payload": "x" * 32768})[0] != 413:
            raise RuntimeError(f"{name} must reject oversized requests")


def check_gateway():
    status, body = curl("http://127.0.0.1:8080/metrics")
    if status != 200:
        raise RuntimeError(f"Gateway metrics: HTTP {status}")
    values = dict(line.split() for line in body.splitlines() if line.startswith("trassa_"))
    for name in ("flow", "quality"):
        success = int(values[f"trassa_{name}_remote_success_total"])
        fallback = int(values[f"trassa_{name}_fallback_total"])
        print(f"Gateway {name}: {success} remote, {fallback} fallback")
        if not success or fallback:
            raise RuntimeError("Run flow queries and a quality report on a healthy, fresh stack")


if __name__ == "__main__":
    check_services()
    check_gateway()
