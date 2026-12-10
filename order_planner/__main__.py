import argparse
import json
from math import isfinite
from pathlib import Path
import sys

from .planner import OBJECTIVES, solve
from .scenario import parse_scenario


def main(argv=None):
    parser = argparse.ArgumentParser(description="Составляет план работ, закупок и денежных операций.")
    parser.add_argument("scenario", type=Path, help="Сценарий в формате JSON")
    parser.add_argument("--objective", choices=(*OBJECTIVES, "all"), default="profit", help="Цель оптимизации")
    parser.add_argument("--time-limit", type=float, default=10, help="Время поиска на каждую цель в секундах")
    args = parser.parse_args(argv)
    if not isfinite(args.time_limit) or args.time_limit <= 0:
        parser.error("--time-limit должен быть положительным конечным числом")
    try:
        scenario = parse_scenario(json.loads(args.scenario.read_text(encoding="utf-8")))
        objectives = OBJECTIVES if args.objective == "all" else (args.objective,)
        plans = [solve(scenario, objective, args.time_limit) for objective in objectives]
    except (OSError, ValueError, OverflowError) as error:
        print(f"Ошибка расчёта: {error}", file=sys.stderr)
        return 2
    print(json.dumps({"plans": plans}, ensure_ascii=False, indent=2))
    return 0 if all("metrics" in plan for plan in plans) else 1


if __name__ == "__main__":
    raise SystemExit(main())
