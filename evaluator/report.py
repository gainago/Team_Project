#!/usr/bin/env python3
"""Export manager-only quality results, or compare saved runs, using only the stdlib."""

import argparse
import csv
from datetime import datetime, timedelta, timezone
import html
import http.cookiejar
import io
import json
import math
import os
from pathlib import Path
import sys
import time
import urllib.error
import urllib.parse
import urllib.request


METRICS = (
    ("route_edge_recall", "Восстановлено рёбер по длине", "≥ 80%", 0.80, "min"),
    ("identity_precision", "Точность связки идентификаторов", "≥ 95%", 0.95, "min"),
    ("flow_mape", "MAPE потока", "≤ 15%", 0.15, "max"),
    ("ci90_coverage", "Покрытие 90% интервала", "≥ 85%", 0.85, "min"),
    ("position_median_m", "Медианная ошибка положения, м", "—", None, None),
    ("position_mean_m", "Средняя ошибка положения, м", "—", None, None),
)
AREAS = {"m4": "М-4 «Дон»", "kashira": "Каширское шоссе", "vidnoe": "Видное"}
MOSCOW = timezone(timedelta(hours=3))
SUMMARY_FIELDS = (
    "config", "fingerprint", "from", "to", "agents", "observations", "observers",
    "graph_nodes", "graph_edges", "generation_s", "storage_mode",
)


class ReportError(Exception):
    """An actionable acquisition or report validation error."""


def number(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(value)


def assessment(value, threshold, direction):
    if value is None:
        return "нет данных"
    if threshold is None:
        return "без порога"
    passed = value >= threshold if direction == "min" else value <= threshold
    return "выполнен" if passed else "не выполнен"


def moscow_timestamp(value):
    try:
        timestamp = datetime.fromisoformat(value)
        if timestamp.utcoffset() is not None:
            return timestamp.astimezone(MOSCOW)
    except (TypeError, ValueError, OverflowError):
        pass
    raise ReportError("Некорректная дата или часовой пояс в отчёте")


def validate_interval(record, start, end):
    if moscow_timestamp(record.get(start)) >= moscow_timestamp(record.get(end)):
        raise ReportError(f"Некорректный интервал {start}…{end}")


def validate_run(run):
    if not isinstance(run, dict):
        raise ReportError("Прогон должен быть объектом JSON")
    summary, quality = run.get("summary"), run.get("quality")
    if not isinstance(summary, dict) or not isinstance(quality, dict):
        raise ReportError("В прогоне нужны summary и quality")
    fingerprint = summary.get("fingerprint")
    if not isinstance(fingerprint, str) or not fingerprint or quality.get("fingerprint") != fingerprint:
        raise ReportError("Отчёт качества и сводка относятся к разным моделям")
    if "test_to" in quality:
        validate_interval(quality, "test_from", "test_to")
    unavailable = quality.get("unavailable_areas", [])
    if not isinstance(unavailable, list) or not all(
        isinstance(item, dict) and isinstance(item.get("area"), str) and isinstance(item.get("reason"), str)
        for item in unavailable
    ):
        raise ReportError("Некорректные данные о недоступных участках")
    config = summary.get("config")
    if not isinstance(config, dict):
        raise ReportError("В сводке отсутствует конфигурация")
    for field in ("agents", "days", "cameras", "seed"):
        value = config.get(field)
        if not isinstance(value, int) or isinstance(value, bool) or value < 0:
            raise ReportError(f"Некорректный параметр конфигурации: {field}")
    metrics = quality.get("metrics")
    if not isinstance(metrics, dict):
        raise ReportError("В отчёте отсутствуют metrics")
    for key, *_ in METRICS:
        value = metrics.get(key)
        if value is not None and (not number(value) or value < 0):
            raise ReportError(f"Некорректная метрика: {key}")
        if key in ("route_edge_recall", "identity_precision", "ci90_coverage") and value is not None and value > 1:
            raise ReportError(f"Метрика вне диапазона 0…1: {key}")
    samples = quality.get("samples")
    if not isinstance(samples, list):
        raise ReportError("В отчёте отсутствует массив samples")
    for sample in samples:
        if not isinstance(sample, dict) or not isinstance(sample.get("area"), str):
            raise ReportError("Некорректный участок в samples")
        hour = sample.get("hour")
        if not isinstance(hour, int) or isinstance(hour, bool) or not 0 <= hour < 24:
            raise ReportError("Некорректный час в samples")
        if "from" in sample or "to" in sample:
            validate_interval(sample, "from", "to")
        for key in ("truth", "estimate"):
            if not number(sample.get(key)) or sample[key] < 0:
                raise ReportError(f"Некорректное значение samples.{key}")
        bounds = sample.get("ci90")
        if not isinstance(bounds, list) or len(bounds) != 2 or not all(number(v) for v in bounds) or not 0 <= bounds[0] <= bounds[1]:
            raise ReportError("Некорректный доверительный интервал в samples")
        if sample.get("error") is not None and (not number(sample["error"]) or sample["error"] < 0):
            raise ReportError("Некорректная ошибка в samples")
        if not isinstance(sample.get("covered"), bool):
            raise ReportError("Некорректный признак covered в samples")
    return run


class Client:
    def __init__(self, base_url, timeout):
        url = urllib.parse.urlsplit(base_url)
        if url.scheme not in ("http", "https") or not url.hostname or url.username or url.password or url.query or url.fragment:
            raise ReportError("base-url должен быть HTTP(S) URL без пароля, query и fragment")
        self.base_url = base_url.rstrip("/")
        self.timeout = timeout
        self.opener = urllib.request.build_opener(
            urllib.request.ProxyHandler({}),
            urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()),
        )

    def request(self, path, body=None):
        data = None if body is None else json.dumps(body).encode("utf-8")
        request = urllib.request.Request(
            self.base_url + path, data=data, headers={"Content-Type": "application/json"}
        )
        try:
            with self.opener.open(request, timeout=self.timeout) as response:
                result = json.load(response)
            if not isinstance(result, dict):
                raise ReportError(f"Ответ {path} должен быть объектом JSON")
            return result
        except urllib.error.HTTPError as error:
            # Do not echo response bodies: they may contain credentials or request details.
            if error.code in (401, 403):
                raise ReportError("Доступ запрещён; проверьте TRASSA_MANAGER_PASSWORD") from error
            raise ReportError(f"HTTP {error.code}: {path}") from error
        except (OSError, ValueError) as error:
            raise ReportError(f"Не удалось прочитать ответ {path}: {error}") from error

    def collect(self, wait_seconds):
        self.request("/login", {"role": "manager", "password": os.environ.get("TRASSA_MANAGER_PASSWORD", "")})
        deadline = time.monotonic() + wait_seconds
        while True:
            status = self.request("/simulation/status")
            summary = self.request("/summary")
            if not status.get("running"):
                if status.get("error"):
                    raise ReportError("Последняя генерация завершилась с ошибкой; проверьте статус модели")
                if summary.get("ready"):
                    break
            if time.monotonic() >= deadline:
                raise ReportError("Истекло время ожидания готовой модели")
            time.sleep(min(1.0, max(0.0, deadline - time.monotonic())))
        quality = self.request("/quality/report")
        after = self.request("/summary")
        if after.get("fingerprint") != summary.get("fingerprint") or after.get("config") != summary.get("config"):
            raise ReportError("Модель изменилась во время оценки; повторите экспорт")
        return validate_run({
            "summary": {key: summary[key] for key in SUMMARY_FIELDS if key in summary},
            "quality": quality,
        })


def read_runs(paths):
    runs = []
    for path in paths:
        try:
            document = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, ValueError) as error:
            raise ReportError(f"Не удалось прочитать {path}: {error}") from error
        if not isinstance(document, dict) or document.get("schema_version") != 1 or not isinstance(document.get("runs"), list) or not document["runs"]:
            raise ReportError(f"{path}: нужен report.json со schema_version=1 и непустым runs")
        runs.extend(validate_run(run) for run in document["runs"])
    return runs


def csv_text(rows):
    stream = io.StringIO(newline="")
    writer = csv.writer(stream)
    for row in rows:
        # Text from offline reports must remain text when opened by a spreadsheet.
        writer.writerow(["'" + value if isinstance(value, str) and value.lstrip().startswith(("=", "+", "-", "@")) else value for value in row])
    return "\ufeff" + stream.getvalue()


def text_value(value, percent=False):
    if value is None:
        return "—"
    if percent:
        return f"{value * 100:.1f}%"
    return f"{value:,.1f}" if isinstance(value, float) else str(value)


def sample_label(sample):
    area = AREAS.get(sample["area"], sample["area"])
    if "from" in sample:
        start, end = moscow_timestamp(sample["from"]), moscow_timestamp(sample["to"])
        return f"{area} · {start:%d.%m.%Y %H:%M}–{end:%H:%M}"
    return f'{area} · {sample["hour"]:02d}:00'


def html_report(runs, generated_at):
    esc = lambda value: html.escape(str(value), quote=True)
    sections = []
    for index, run in enumerate(runs, 1):
        summary, quality = run["summary"], run["quality"]
        config = summary["config"]
        metrics = []
        for key, label, target, threshold, direction in METRICS:
            value = quality["metrics"].get(key)
            status = assessment(value, threshold, direction)
            color = "pass" if status == "выполнен" else "fail" if status == "не выполнен" else ""
            metrics.append(f'<tr><th scope="row">{label}</th><td>{text_value(value, not key.endswith("_m"))}</td><td>{target}</td><td class="{color}">{status}</td></tr>')
        rows, bars = [], []
        peak = max((max(s["truth"], s["estimate"]) for s in quality["samples"]), default=1) or 1
        for sample in quality["samples"]:
            label = sample_label(sample)
            error = sample.get("error") if sample["truth"] else None
            rows.append(f'<tr><th scope="row">{esc(label)}</th><td>{text_value(sample["truth"])}</td><td>{text_value(sample["estimate"])}</td><td>{sample["ci90"][0]} – {sample["ci90"][1]}</td><td>{text_value(error, True)}</td><td>{"Да" if sample["covered"] else "Нет"}</td></tr>')
            bars.append(f'<div class="bar-row"><span>{esc(label)}</span><div aria-hidden="true"><i class="truth" style="width:{sample["truth"] / peak * 100:.2f}%"></i><i class="estimate" style="width:{sample["estimate"] / peak * 100:.2f}%"></i></div></div>')
        if "test_to" in quality:
            start = moscow_timestamp(quality["test_from"])
            end = moscow_timestamp(quality["test_to"])
            period = f"Период оценки с {start:%d.%m.%Y %H:%M} до {end:%d.%m.%Y %H:%M} МСК."
        else:
            period = f'Окна относятся к первым суткам оценки с {quality.get("test_from", "—")}.'
        warnings = "".join(
            f'<li>{esc(AREAS.get(item["area"], item["area"]))} — {esc(item["reason"])}</li>'
            for item in quality.get("unavailable_areas", [])
        )
        warning_list = f"<p>Участки без оценки</p><ul>{warnings}</ul>" if warnings else ""
        sections.append(f'''<section>
<h2>Прогон {index} · K = {config["cameras"]}</h2>
<p>{esc(json.dumps(config, ensure_ascii=False, sort_keys=True))}</p>
<p>Отпечаток модели: <code>{esc(summary["fingerprint"])}</code> · наблюдений: {esc(summary.get("observations", "—"))} · хранение: {esc(summary.get("storage_mode", "—"))}</p>
<p>{esc(quality.get("split", "—"))}. {esc(period)}
Маршрутов: {esc(quality.get("route_samples", "—"))}; непустых окон потока: {esc(quality.get("flow_samples", "—"))}.</p>
{warning_list}
<div class="scroll"><table><caption>Метрики и пороги</caption><thead><tr><th>Метрика</th><th>Значение</th><th>Порог</th><th>Результат</th></tr></thead><tbody>{''.join(metrics)}</tbody></table></div>
<h3>Эталон и оценка потока</h3><p><span class="legend truth"></span> Эталон <span class="legend estimate"></span> Оценка</p>
{''.join(bars) or '<p>Нет контрольных окон.</p>'}
<div class="scroll"><table><caption>Контрольные окна · время МСК</caption><thead><tr><th>Участок и время</th><th>Эталон</th><th>Оценка</th><th>90% интервал</th><th>Ошибка</th><th>Попадание</th></tr></thead><tbody>{''.join(rows)}</tbody></table></div>
<p>{esc(quality.get("disclaimer", ""))}</p>
</section>''')
    comparison = []
    for run in runs:
        config, metrics = run["summary"]["config"], run["quality"]["metrics"]
        comparison.append('<tr>' + ''.join(f'<td>{esc(v)}</td>' for v in (
            config["cameras"], config["seed"], config["agents"], config["days"],
            *(text_value(metrics.get(key), True) for key, *_ in METRICS[:4]),
        )) + '</tr>')
    return f'''<!doctype html>
<html lang="ru"><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>АС ТРАССА — отчёт качества</title>
<style>
:root{{font:16px/1.5 system-ui,sans-serif;color:#203040;background:#f3f6f8}}body{{max-width:1120px;margin:auto;padding:24px}}section,.intro{{background:white;padding:24px;border-radius:12px;margin:20px 0}}h1,h2,h3{{line-height:1.25}}p{{overflow-wrap:anywhere}}.scroll{{overflow-x:auto}}table{{border-collapse:collapse;width:100%;margin:20px 0}}caption{{text-align:left;font-weight:600}}th,td{{text-align:left;padding:10px;border-bottom:1px solid #dce4eb}}thead th{{white-space:nowrap}}.pass{{color:#25623a}}.fail{{color:#a23429}}.bar-row{{display:grid;grid-template-columns:minmax(140px,1fr) 2fr;gap:12px;margin:12px 0}}.bar-row i{{display:block;min-height:9px;margin:3px 0}}.truth{{background:#7898c6}}.estimate{{background:#aecb7e}}.legend{{display:inline-block;width:16px;height:10px}}code{{font-size:.9em}}@media print{{:root{{background:white}}body{{padding:0}}section{{break-inside:avoid;padding:10px 0}}}}
</style><main>
<h1>АС «ТРАССА» · качество текущих алгоритмов</h1>
<div class="intro"><p>Создано: {esc(generated_at)}. Только синтетические данные. Метрики взяты из изолированного эталона серверного evaluator.</p>
<p>Нулевой эталон исключается из MAPE; отсутствующая метрика не означает выполнение порога. Число камер K — параметр конфигурации, фактически размещённых камер может быть меньше.</p>
<p>Сравнивайте K при одинаковых остальных параметрах, данных, версии алгоритмов и ключе HMAC. Каждая строка — отдельный прогон, усреднение не применяется.</p>
</div>
<div class="scroll"><table><caption>Сравнение прогонов</caption><thead><tr><th>K</th><th>Seed</th><th>Агенты</th><th>Сутки</th><th>Рёбра</th><th>Связка ID</th><th>MAPE</th><th>Покрытие CI</th></tr></thead><tbody>{''.join(comparison)}</tbody></table></div>
{''.join(sections)}</main></html>'''


def write_reports(runs, directory):
    if not runs:
        raise ReportError("Нет прогонов для отчёта")
    for run in runs:
        validate_run(run)
    generated_at = datetime.now(timezone.utc).isoformat(timespec="seconds")
    metric_rows = [["run", "fingerprint", "cameras", "seed", "agents", "days", "metric", "value", "target", "result"]]
    sample_rows = [["run", "fingerprint", "cameras", "seed", "test_from", "area", "hour_msk", "truth", "estimate", "ci90_low", "ci90_high", "relative_error", "covered", "window_from", "window_to"]]
    for index, run in enumerate(runs, 1):
        summary, quality = run["summary"], run["quality"]
        config = summary["config"]
        for key, _, target, threshold, direction in METRICS:
            value = quality["metrics"].get(key)
            metric_rows.append([index, summary["fingerprint"], config["cameras"], config["seed"], config["agents"], config["days"], key, value, target, assessment(value, threshold, direction)])
        for sample in quality["samples"]:
            sample_rows.append([
                index, summary["fingerprint"], config["cameras"], config["seed"],
                quality.get("test_from", ""), sample["area"], sample["hour"], sample["truth"],
                sample["estimate"], *sample["ci90"], sample.get("error") if sample["truth"] else None,
                sample["covered"], sample.get("from"), sample.get("to"),
            ])
    contents = {
        "report.json": json.dumps({"schema_version": 1, "generated_at": generated_at, "runs": runs}, ensure_ascii=False, indent=2, allow_nan=False) + "\n",
        "metrics.csv": csv_text(metric_rows),
        "samples.csv": csv_text(sample_rows),
        "report.html": html_report(runs, generated_at),
    }
    directory.mkdir(parents=True, exist_ok=True)
    for name, content in contents.items():
        (directory / name).write_text(content, encoding="utf-8")


def positive_seconds(value):
    try:
        seconds = float(value)
    except ValueError as error:
        raise argparse.ArgumentTypeError("нужно положительное число секунд") from error
    if not math.isfinite(seconds) or seconds <= 0:
        raise argparse.ArgumentTypeError("нужно положительное число секунд")
    return seconds


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--base-url", default="http://127.0.0.1:8080/api/v1", help="корень API запущенного сервера")
    source.add_argument("--input", nargs="+", type=Path, help="сохранённые report.json для офлайн-сравнения")
    parser.add_argument("--output", type=Path, default=Path(".cache/evaluation"), help="каталог JSON, CSV и HTML")
    parser.add_argument("--timeout", type=positive_seconds, default=120, help="таймаут одного HTTP-запроса, секунды")
    parser.add_argument("--wait-seconds", type=positive_seconds, default=300, help="время ожидания модели, секунды")
    args = parser.parse_args(argv)
    try:
        runs = read_runs(args.input) if args.input else [Client(args.base_url, args.timeout).collect(args.wait_seconds)]
        write_reports(runs, args.output)
    except (ReportError, OSError, TypeError, KeyError, ValueError) as error:
        print(f"Ошибка: {error}", file=sys.stderr)
        return 1
    print(f"Сохранено прогонов: {len(runs)}. Отчёт: {args.output / 'report.html'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
