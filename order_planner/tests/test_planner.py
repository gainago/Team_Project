import json
from pathlib import Path
import unittest

from order_planner.planner import OBJECTIVES, solve
from order_planner.scenario import parse_scenario


def plan_for(orders, *, horizon=5, cash=0, materials=(), credit=None, executors=None):
    scenario = {
        "horizon": horizon,
        "initial_cash": cash,
        "orders": orders,
        "materials": list(materials),
        "executors": executors if executors is not None else [{"id": "бригада"}],
    }
    if credit is not None:
        scenario["credit"] = credit
    return solve(parse_scenario(scenario))


class PlannerTests(unittest.TestCase):
    def test_batch_is_funded_by_other_order_and_objectives_select_different_deliveries(self):
        source = Path(__file__).resolve().parents[1] / "example.json"
        scenario = parse_scenario(json.loads(source.read_text(encoding="utf-8")))
        profit, revenue, rating = (solve(scenario, objective) for objective in OBJECTIVES)
        self.assertEqual([profit["status"], revenue["status"], rating["status"]], ["OPTIMAL"] * 3)
        self.assertEqual(profit["metrics"], {"profit": 15500, "revenue": 20000, "rating": 1})
        self.assertEqual(rating["metrics"], {"profit": 13000, "revenue": 20500, "rating": 6})
        self.assertEqual(revenue["metrics"], rating["metrics"])
        for result, size, delivery in ((profit, 8, 4), (rating, 4, 2)):
            self.assertEqual(len(result["purchases"]), 1)
            purchase = result["purchases"][0]
            self.assertEqual((purchase["batch_size"], purchase["batch_count"]), (size, 1))
            self.assertEqual((purchase["order_day"], purchase["arrival_day"]), (1, delivery))
            self.assertEqual(result["orders"][1]["start"], delivery)
            self.assertGreaterEqual(min(row["cash"] for row in result["timeline"]), 0)
        self.assertEqual(rating["orders"][1]["executor"], "Бригада Б")

    def test_batch_remainders_and_initial_stock_can_fund_parallel_work(self):
        orders = [
            {"id": name, "release": 1, "duration": 1, "price": 100, "materials": {"sand": 3}}
            for name in ("A", "B")
        ]
        result = plan_for(
            orders, horizon=2, cash=30, executors=[{"id": "1"}, {"id": "2"}],
            materials=[{"id": "sand", "initial_stock": 2, "batches": [{"size": 2, "cost": 15, "lead_time": 1}]}],
        )
        self.assertEqual(result["status"], "OPTIMAL")
        self.assertEqual([job["start"] for job in result["orders"]], [1, 1])
        self.assertEqual({job["executor"] for job in result["orders"]}, {"1", "2"})
        self.assertEqual(result["purchases"][0]["batch_count"], 2)
        self.assertEqual(result["timeline"][1]["materials"]["sand"], {"received": 4, "used": 6, "stock": 0})

    def test_executor_cannot_overlap_jobs_or_absence(self):
        orders = [{"id": name, "duration": 2, "price": 1} for name in ("A", "B")]
        result = plan_for(orders, executors=[{"id": "бригада", "unavailable": [[2, 3]]}])
        self.assertEqual([(job["start"], job["end"]) for job in result["orders"]], [(0, 2), (3, 5)])

    def test_overdraft_rounds_daily_interest_and_rejects_exceeding_limit(self):
        order = {"id": "заказ", "duration": 1, "price": 130, "materials": {"sand": 1}}
        material = {"id": "sand", "batches": [{"size": 1, "cost": 100, "lead_time": 1}]}
        accepted = plan_for([order], horizon=3, materials=[material], credit={"limit": 102, "interest_bps": 100})
        self.assertEqual(accepted["metrics"]["profit"], 27)
        self.assertEqual([row["cash"] for row in accepted["timeline"]], [-100, -101, 27, 27])
        self.assertEqual([row["interest"] for row in accepted["timeline"]], [0, 1, 2, 0])
        for limit in (0, 100):
            rejected = plan_for([order], horizon=3, materials=[material], credit={"limit": limit, "interest_bps": 100})
            self.assertEqual(rejected["deferred_orders"], ["заказ"])
        no_repayment = plan_for(
            [dict(order, price=102, required=True)], horizon=3, materials=[material],
            credit={"limit": 102, "interest_bps": 100},
        )
        self.assertEqual(no_repayment, {"objective": "profit", "status": "INFEASIBLE"})

    def test_late_arrival_is_deferred_and_overlapping_required_orders_are_infeasible(self):
        job = {"id": "будущий", "release": 8, "duration": 1, "price": 50, "prepayment": 10}
        future = plan_for([job], horizon=2)
        self.assertEqual(future["deferred_orders"], ["будущий"])
        self.assertEqual(future["metrics"]["revenue"], 0)
        required = [{"id": name, "duration": 2, "price": 50, "required": True} for name in ("A", "B")]
        self.assertEqual(plan_for(required, horizon=2), {"objective": "profit", "status": "INFEASIBLE"})

    def test_scenario_rejects_unknown_material_and_prepayment_over_price(self):
        with self.assertRaisesRegex(ValueError, "неизвестные материалы"):
            plan_for([{"id": "A", "duration": 1, "price": 50, "materials": {"sand": 1}}])
        with self.assertRaisesRegex(ValueError, "предоплата превышает цену"):
            plan_for([{"id": "A", "duration": 1, "price": 50, "prepayment": 51}])


if __name__ == "__main__":
    unittest.main()
