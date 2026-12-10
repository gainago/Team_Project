import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
from threading import Lock

from .planner import OBJECTIVES, solve
from .scenario import parse_scenario


ROOT = Path(__file__).resolve().parent
ASSETS = {
    "/": (ROOT / "web_ui/index.html", "text/html; charset=utf-8"),
    "/app.css": (ROOT / "web_ui/app.css", "text/css; charset=utf-8"),
    "/app.js": (ROOT / "web_ui/app.js", "text/javascript; charset=utf-8"),
    "/editor.js": (ROOT / "web_ui/editor.js", "text/javascript; charset=utf-8"),
    "/example.json": (ROOT / "example.json", "application/json; charset=utf-8"),
    "/examples/workshop.json": (ROOT / "examples/workshop.json", "application/json; charset=utf-8"),
    "/manrope.ttf": (ROOT.parent / "gateway/static/vendor/manrope-regular.ttf", "font/ttf"),
    "/manrope-bold.ttf": (ROOT.parent / "gateway/static/vendor/manrope-bold.ttf", "font/ttf"),
}
CALCULATION = Lock()


class PlannerHandler(BaseHTTPRequestHandler):
    def reply(self, status, content_type, body):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        self.wfile.write(body)

    def json_reply(self, status, data):
        self.reply(status, "application/json; charset=utf-8", json.dumps(data, ensure_ascii=False).encode())

    def local_request(self):
        port = self.server.server_port
        hosts = {f"127.0.0.1:{port}", f"localhost:{port}"}
        host = self.headers.get("Host")
        origin = self.headers.get("Origin")
        return host in hosts and (origin is None or origin == f"http://{host}")

    def do_GET(self):
        if not self.local_request():
            return self.json_reply(403, {"error": "Откройте планировщик по локальному адресу"})
        asset = ASSETS.get(self.path)
        if asset is None:
            return self.json_reply(404, {"error": "Страница не найдена"})
        path, content_type = asset
        self.reply(200, content_type, path.read_bytes())

    def do_POST(self):
        if not self.local_request():
            return self.json_reply(403, {"error": "Откройте планировщик по локальному адресу"})
        if self.path not in ("/api/solve", "/api/validate"):
            return self.json_reply(404, {"error": "Путь не найден"})
        if self.headers.get_content_type() != "application/json":
            return self.json_reply(415, {"error": "Сценарий должен быть в формате JSON"})
        try:
            size = int(self.headers.get("Content-Length", 0))
            if not 0 < size <= 512 * 1024:
                raise ValueError("Размер сценария должен быть от 1 байта до 512 КБ")
            scenario = parse_scenario(json.loads(self.rfile.read(size)))
            model_size = scenario.horizon * (
                1 + len(scenario.orders) + len(scenario.materials) + sum(len(m.batches) for m in scenario.materials)
            )
            if model_size > 50_000:
                raise ValueError("Для расчёта в браузере сократите горизонт или число заказов и материалов")
            if self.path == "/api/validate":
                return self.json_reply(200, {"valid": True})
            if not CALCULATION.acquire(timeout=35):
                return self.json_reply(409, {"error": "Другой расчёт выполняется. Повторите после его завершения."})
            try:
                plans = [solve(scenario, objective) for objective in OBJECTIVES]
            finally:
                CALCULATION.release()
        except (ValueError, OverflowError) as error:
            return self.json_reply(400, {"error": str(error)})
        self.json_reply(200, {"plans": plans, "horizon": scenario.horizon})


def main():
    parser = argparse.ArgumentParser(description="Запускает локальный веб-интерфейс планировщика.")
    parser.add_argument("--port", type=int, default=18081)
    args = parser.parse_args()
    if not 1 <= args.port <= 65535:
        parser.error("--port должен быть числом от 1 до 65535")
    with ThreadingHTTPServer(("127.0.0.1", args.port), PlannerHandler) as server:
        print(f"Планировщик Rosl: http://127.0.0.1:{args.port}", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
