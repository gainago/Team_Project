"""Report semantics and HTTP snapshot consistency; no running server required."""

import copy
import csv
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock, patch

from evaluator.report import (
    Client, ReportError, assessment, html_report, main, read_runs, validate_run, write_reports,
)


def fixture(cameras=10, fingerprint="model-42"):
    return {
        "summary": {
            "ready": True,
            "config": {"agents": 50, "days": 1, "cameras": cameras, "seed": 42},
            "fingerprint": fingerprint,
            "observations": 240,
            "storage_mode": "local",
        },
        "quality": {
            "fingerprint": fingerprint,
            "split": "Разведочная оценка: менее 5 суток",
            "test_from": "2026-10-12T21:00:00Z",
            "route_samples": 24,
            "flow_samples": 1,
            "metrics": {
                "route_edge_recall": 0.8,
                "identity_precision": 0.95,
                "flow_mape": 0.1,
                "ci90_coverage": 1.0,
                "position_mean_m": 80.0,
                "position_median_m": None,
            },
            "samples": [
                {"area": "m4", "hour": 8, "truth": 20, "estimate": 22,
                 "ci90": [18, 26], "error": 0.1, "covered": True},
                {"area": "vidnoe", "hour": 13, "truth": 0, "estimate": 2,
                 "ci90": [0, 4], "error": 0, "covered": True},
            ],
            "disclaimer": "Только синтетические данные",
        },
    }


class ReportTests(unittest.TestCase):
    def test_missing_metrics_do_not_pass_and_thresholds_are_inclusive(self):
        self.assertEqual(assessment(None, 0.15, "max"), "нет данных")
        self.assertEqual(assessment(0.15, 0.15, "max"), "выполнен")
        self.assertEqual(assessment(0.8, 0.8, "min"), "выполнен")
        self.assertEqual(assessment(0.79, 0.8, "min"), "не выполнен")
        self.assertEqual(assessment(300, None, None), "без порога")
        run = fixture()
        run["quality"]["metrics"]["flow_mape"] = None
        document = html_report([run], "2026-11-20T10:00:00+00:00")
        self.assertIn('>нет данных</td>', document)
        self.assertNotIn("None", document)

    def test_rejects_mixed_models_and_invalid_numbers(self):
        run = fixture()
        run["quality"]["fingerprint"] = "another-model"
        with self.assertRaisesRegex(ReportError, "разным моделям"):
            validate_run(run)
        for value in (float("nan"), float("inf"), -0.1, True, "0.9", 1.1):
            with self.subTest(value=value):
                run = fixture()
                run["quality"]["metrics"]["route_edge_recall"] = value
                with self.assertRaises(ReportError):
                    validate_run(run)
        run = fixture()
        run["quality"]["metrics"]["flow_mape"] = 2.0
        validate_run(run)  # Relative errors can exceed 100%.

    def test_rejects_invalid_intervals_and_sample_fields(self):
        for key, value in (("ci90", [30, 10]), ("ci90", [0]), ("hour", 24),
                           ("covered", "false"), ("truth", -1)):
            with self.subTest(key=key, value=value):
                run = fixture()
                run["quality"]["samples"][0][key] = value
                with self.assertRaises(ReportError):
                    validate_run(run)

    def test_artifacts_preserve_values_and_zero_truth_is_not_zero_error(self):
        with tempfile.TemporaryDirectory() as temp:
            output = Path(temp)
            run = fixture()
            write_reports([run], output)
            self.assertEqual({p.name for p in output.iterdir()},
                             {"report.json", "metrics.csv", "samples.csv", "report.html"})
            self.assertEqual(read_runs([output / "report.json"]), [run])
            rows = list(csv.DictReader(io.StringIO((output / "samples.csv").read_text(encoding="utf-8-sig"))))
            self.assertEqual(rows[0]["relative_error"], "0.1")
            self.assertEqual(rows[1]["relative_error"], "")
            metrics = list(csv.DictReader(io.StringIO((output / "metrics.csv").read_text(encoding="utf-8-sig"))))
            median = next(row for row in metrics if row["metric"] == "position_median_m")
            self.assertEqual(median["value"], "")
            self.assertEqual(median["result"], "нет данных")

    def test_exports_dated_windows_alongside_older_reports(self):
        run = fixture()
        run["summary"]["config"]["days"] = 7
        quality = run["quality"]
        quality.update(
            split="Тестовые сутки 5–7",
            test_from="2026-10-16T21:00:00Z",
            test_to="2026-10-19T21:00:00Z",
            unavailable_areas=[{"area": "kashira", "reason": "На участке нет рёбер"}],
        )
        quality["samples"][0].update({"from": "2026-10-17T05:00:00Z", "to": "2026-10-17T06:00:00Z"})
        quality["samples"][1].update({"from": "2026-10-18T10:00:00Z", "to": "2026-10-18T11:00:00Z"})

        with tempfile.TemporaryDirectory() as temp:
            output = Path(temp)
            runs = [run, fixture()]
            write_reports(runs, output)
            self.assertEqual(read_runs([output / "report.json"]), runs)
            rows = list(csv.DictReader(io.StringIO((output / "samples.csv").read_text(encoding="utf-8-sig"))))
            self.assertEqual(rows[0]["window_from"], "2026-10-17T05:00:00Z")
            self.assertEqual(rows[1]["window_to"], "2026-10-18T11:00:00Z")
            self.assertEqual(rows[2]["window_from"], "")
            document = (output / "report.html").read_text()
            self.assertIn("17.10.2026 08:00–09:00", document)
            self.assertIn("18.10.2026 13:00–14:00", document)
            self.assertIn("Каширское шоссе — На участке нет рёбер", document)

        quality["samples"][0]["to"] = "2026-10-17T05:00:00+03:00"
        with self.assertRaisesRegex(ReportError, "Некорректный интервал"):
            validate_run(run)

    def test_html_escapes_text_and_csv_preserves_formula_like_text(self):
        run = fixture()
        run["quality"]["split"] = '<script>alert("x")</script>'
        run["quality"]["samples"][0]["area"] = " =2+2"
        run["summary"]["config"]["scenario"] = '<img src=x onerror="alert(1)">'
        with tempfile.TemporaryDirectory() as temp:
            output = Path(temp)
            write_reports([run], output)
            document = (output / "report.html").read_text()
            self.assertNotIn("<script>", document)
            self.assertNotIn("<img", document)
            self.assertIn("&lt;script&gt;", document)
            rows = list(csv.DictReader(io.StringIO((output / "samples.csv").read_text(encoding="utf-8-sig"))))
            self.assertEqual(rows[0]["area"], "' =2+2")

    def test_offline_comparison_keeps_camera_configs_separate(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            a, b = fixture(10, "a"), fixture(50, "b")
            write_reports([a], root / "a")
            write_reports([b], root / "b")
            with patch("evaluator.report.Client") as client:
                self.assertEqual(main(["--input", str(root / "a/report.json"),
                                       str(root / "b/report.json"), "--output", str(root / "combined")]), 0)
                client.assert_not_called()
            self.assertEqual(read_runs([root / "combined/report.json"]), [a, b])

    def test_invalid_input_does_not_create_output(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            source, output = root / "bad.json", root / "output"
            for document in ({"schema_version": 2, "runs": [fixture()]},
                             {"schema_version": 1, "runs": []}, []):
                source.write_text(json.dumps(document))
                with patch("sys.stderr", new_callable=io.StringIO):
                    self.assertEqual(main(["--input", str(source), "--output", str(output)]), 1)
                self.assertFalse(output.exists())


class ClientTests(unittest.TestCase):
    def test_waits_for_generation_and_collects_without_writing_model(self):
        run = fixture()
        client = Client("http://localhost:8080/api/v1", 120)
        client.request = Mock(side_effect=[
            {"role": "manager", "csrf": "not-persisted"},
            {"running": True}, run["summary"],
            {"running": False, "error": None}, run["summary"],
            run["quality"], run["summary"],
        ])
        with patch.dict("os.environ", {"TRASSA_MANAGER_PASSWORD": "not-persisted"}), patch("evaluator.report.time.sleep"):
            actual = client.collect(300)
        self.assertEqual(actual["quality"], run["quality"])
        self.assertNotIn("not-persisted", json.dumps(actual))
        self.assertNotIn("ready", actual["summary"])
        self.assertEqual(client.request.call_args_list[0].args,
                         ("/login", {"role": "manager", "password": "not-persisted"}))
        self.assertTrue(all("/simulation/start" not in call.args for call in client.request.call_args_list))

    def test_rejects_dataset_change_during_evaluation(self):
        run = fixture()
        for field, value in (("fingerprint", "new-model"),
                             ("config", {**run["summary"]["config"], "cameras": 100})):
            with self.subTest(field=field):
                client = Client("http://localhost/api/v1", 120)
                after = copy.deepcopy(run["summary"])
                after[field] = value
                client.request = Mock(side_effect=[{}, {"running": False}, run["summary"], run["quality"], after])
                with self.assertRaisesRegex(ReportError, "изменилась"):
                    client.collect(300)

    def test_timeout_and_failed_generation_are_errors(self):
        client = Client("http://localhost/api/v1", 120)
        client.request = Mock(side_effect=[{}, {"running": True}, {"ready": False}])
        with patch("evaluator.report.time.monotonic", side_effect=[0, 6]):
            with self.assertRaisesRegex(ReportError, "время ожидания"):
                client.collect(5)
        client.request = Mock(side_effect=[{}, {"running": False, "error": "failed"}, fixture()["summary"]])
        with self.assertRaisesRegex(ReportError, "генерация"):
            client.collect(5)

    def test_rejects_urls_containing_credentials_or_non_http_schemes(self):
        for url in ("file:///etc/passwd", "http://user:password@localhost/api/v1",
                    "http://localhost/api/v1?secret=x", "http://localhost/#secret"):
            with self.subTest(url=url), self.assertRaises(ReportError):
                Client(url, 120)


if __name__ == "__main__":
    unittest.main()
