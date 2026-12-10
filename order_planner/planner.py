from collections import defaultdict
from dataclasses import dataclass
from time import monotonic

from ortools.sat.python import cp_model

from .scenario import Batch, Order, Scenario


OBJECTIVES = ("profit", "revenue", "rating")


@dataclass(frozen=True)
class ScheduledOrder:
    order: Order
    active: cp_model.IntVar
    start: cp_model.IntVar
    assignments: dict[str, cp_model.IntVar]


@dataclass(frozen=True)
class Purchase:
    material: str
    batch: Batch
    day: int
    count: cp_model.IntVar


def _schedule_orders(model, scenario):
    busy = {
        executor.id: [
            model.new_fixed_size_interval_var(start, min(end, scenario.horizon) - start, f"absence:{executor.id}:{start}")
            for start, end in executor.unavailable
            if start < scenario.horizon
        ]
        for executor in scenario.executors
    }
    orders = []
    consumption = defaultdict(list)
    advances = defaultdict(list)
    settlements = defaultdict(list)
    ratings = []
    completion = []
    for order in scenario.orders:
        active = model.new_bool_var(f"accepted:{order.id}")
        start = model.new_int_var(0, scenario.horizon, f"start:{order.id}")
        last_start = min(scenario.horizon, order.latest_finish) - order.duration
        starts = {
            day: model.new_bool_var(f"start:{order.id}:{day}")
            for day in range(order.release, last_start + 1)
        }
        model.add(sum(starts.values()) == active)
        model.add(start == sum(day * choice for day, choice in starts.items()))
        if order.required:
            model.add(active == 1)
        assignments = {}
        for executor in order.executors:
            assigned = model.new_bool_var(f"assign:{order.id}:{executor}")
            assignments[executor] = assigned
            busy[executor].append(model.new_optional_fixed_size_interval_var(
                start, order.duration, assigned, f"job:{order.id}:{executor}",
            ))
        model.add(sum(assignments.values()) == active)
        advances[order.release].append(order.prepayment * active)
        for day, choice in starts.items():
            end = day + order.duration
            for material, amount in order.materials.items():
                consumption[material, day].append(amount * choice)
            bonus = order.rush_bonus if end <= order.rush_deadline else 0
            settlements[end].append((order.price - order.prepayment + bonus) * choice)
            rating = order.rating_on_time if end <= order.deadline else order.rating_late
            ratings.append(rating * choice)
            completion.append((scenario.horizon + 1 - end) * choice)
        orders.append(ScheduledOrder(order, active, start, assignments))
    for intervals in busy.values():
        model.add_no_overlap(intervals)
    return orders, consumption, advances, settlements, sum(ratings), sum(completion)


def _plan_purchases(model, scenario, consumption):
    purchases = []
    costs = defaultdict(list)
    deliveries = defaultdict(list)
    stocks = {}
    for material in scenario.materials:
        demand = sum(order.materials.get(material.id, 0) for order in scenario.orders)
        stock_upper = material.initial_stock
        for index, batch in enumerate(material.batches):
            purchase_days = range(scenario.horizon - batch.lead_time)
            if not demand or not purchase_days:
                continue
            max_batches = (demand + batch.size - 1) // batch.size
            batch_counts = []
            for day in purchase_days:
                count = model.new_int_var(0, max_batches, f"buy:{material.id}:{index}:{day}")
                batch_counts.append(count)
                purchases.append(Purchase(material.id, batch, day, count))
                costs[day].append(batch.cost * count)
                deliveries[material.id, day + batch.lead_time].append(batch.size * count)
            model.add(sum(batch_counts) <= max_batches)
            stock_upper += batch.size * max_batches
        previous = material.initial_stock
        for day in range(scenario.horizon + 1):
            stock = model.new_int_var(0, stock_upper, f"stock:{material.id}:{day}")
            model.add(stock == previous + sum(deliveries[material.id, day]) - sum(consumption[material.id, day]))
            stocks[material.id, day] = stock
            previous = stock
    return purchases, costs, deliveries, stocks


def _track_cash(model, scenario, advances, settlements, costs):
    balances = []
    fees = [0]
    previous = scenario.initial_cash
    max_balance = previous + sum(order.price + order.rush_bonus for order in scenario.orders)
    max_fee = (scenario.credit_limit * scenario.interest_bps + 9_999) // 10_000
    for day in range(scenario.horizon + 1):
        balance = model.new_int_var(-scenario.credit_limit, max_balance, f"balance:{day}")
        model.add(balance == previous + sum(advances[day]) + sum(settlements[day]) - fees[day] - sum(costs[day]))
        balances.append(balance)
        fee = 0
        if max_fee and day < scenario.horizon:
            debt = model.new_int_var(0, scenario.credit_limit, f"debt:{day}")
            model.add_max_equality(debt, [0, -balance])
            fee = model.new_int_var(0, max_fee, f"interest:{day + 1}")
            model.add_division_equality(fee, debt * scenario.interest_bps + 9_999, 10_000)
        fees.append(fee)
        previous = balance
    model.add(balances[-1] >= 0)
    return balances, fees[:-1]


def _optimize(model, goals, time_limit):
    deadline = monotonic() + time_limit
    solution = None
    primary_status = None
    primary_bound = None
    for index, expression in enumerate(goals):
        if index and isinstance(expression, int):
            continue
        model.maximize(expression)
        if error := model.validate():
            raise ValueError(f"Модель превышает ограничения решателя или недопустима: {error}")
        remaining = deadline - monotonic()
        if index and remaining <= 0:
            break
        solver = cp_model.CpSolver()
        solver.parameters.max_time_in_seconds = max(0.001, remaining)
        solver.parameters.num_workers = 4
        status = solver.solve(model)
        if index == 0:
            primary_status = solver.status_name(status)
            if status in (cp_model.OPTIMAL, cp_model.FEASIBLE):
                primary_bound = solver.best_objective_bound
        if status not in (cp_model.OPTIMAL, cp_model.FEASIBLE):
            break
        solution = solver
        if status != cp_model.OPTIMAL:
            break
        model.add(expression == solver.value(expression))
    return solution, primary_status, primary_bound


def solve(scenario: Scenario, objective: str = "profit", time_limit: float = 10.0):
    model = cp_model.CpModel()
    orders, consumption, advances, settlements, rating, completion = _schedule_orders(model, scenario)
    purchases, costs, deliveries, stocks = _plan_purchases(model, scenario, consumption)
    balances, fees = _track_cash(model, scenario, advances, settlements, costs)
    profit = balances[-1] - scenario.initial_cash
    revenue = sum(sum(advances[day]) + sum(settlements[day]) for day in range(scenario.horizon + 1))
    metrics = {"profit": profit, "revenue": revenue, "rating": rating}
    goals = [metrics[objective]]
    if objective != "profit":
        goals.append(profit)
    goals.extend((completion, -sum(purchase.count for purchase in purchases)))
    solver, status, bound = _optimize(model, goals, time_limit)
    report = {"objective": objective, "status": status}
    if solver is None:
        return report

    report["metrics"] = {name: solver.value(expression) for name, expression in metrics.items()}
    report["objective_bound"] = bound
    report["orders"] = []
    report["deferred_orders"] = []
    for item in orders:
        order = item.order
        if not solver.boolean_value(item.active):
            report["deferred_orders"].append(order.id)
            continue
        start = solver.value(item.start)
        end = start + order.duration
        report["orders"].append({
            "id": order.id,
            "executor": next(key for key, chosen in item.assignments.items() if solver.boolean_value(chosen)),
            "start": start,
            "end": end,
            "on_time": end <= order.deadline,
            "prepayment": order.prepayment,
            "settlement": order.price - order.prepayment + (order.rush_bonus if end <= order.rush_deadline else 0),
        })
    report["orders"].sort(key=lambda row: (row["start"], row["executor"], row["id"]))
    report["purchases"] = []
    for item in purchases:
        count = solver.value(item.count)
        if count:
            report["purchases"].append({
                "material": item.material,
                "order_day": item.day,
                "arrival_day": item.day + item.batch.lead_time,
                "batch_size": item.batch.size,
                "batch_count": count,
                "quantity": count * item.batch.size,
                "cost": count * item.batch.cost,
            })
    report["purchases"].sort(key=lambda row: (row["order_day"], row["material"], row["arrival_day"], row["batch_size"]))
    report["timeline"] = [
        {
            "day": day,
            "prepayments": solver.value(sum(advances[day])),
            "settlements": solver.value(sum(settlements[day])),
            "purchase_cost": solver.value(sum(costs[day])),
            "interest": solver.value(fees[day]),
            "cash": solver.value(balances[day]),
            "materials": {
                material.id: {
                    "received": solver.value(sum(deliveries[material.id, day])),
                    "used": solver.value(sum(consumption[material.id, day])),
                    "stock": solver.value(stocks[material.id, day]),
                }
                for material in scenario.materials
            },
        }
        for day in range(scenario.horizon + 1)
    ]
    return report
