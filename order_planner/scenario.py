from dataclasses import dataclass


@dataclass(frozen=True)
class Executor:
    id: str
    unavailable: tuple[tuple[int, int], ...]


@dataclass(frozen=True)
class Batch:
    size: int
    cost: int
    lead_time: int


@dataclass(frozen=True)
class Material:
    id: str
    initial_stock: int
    batches: tuple[Batch, ...]


@dataclass(frozen=True)
class Order:
    id: str
    release: int
    duration: int
    deadline: int
    latest_finish: int
    required: bool
    price: int
    prepayment: int
    rush_deadline: int
    rush_bonus: int
    rating_on_time: int
    rating_late: int
    materials: dict[str, int]
    executors: tuple[str, ...]


@dataclass(frozen=True)
class Scenario:
    horizon: int
    initial_cash: int
    credit_limit: int
    interest_bps: int
    executors: tuple[Executor, ...]
    materials: tuple[Material, ...]
    orders: tuple[Order, ...]


def _object(value, path, allowed=None):
    if not isinstance(value, dict):
        raise ValueError(f"{path}: ожидается объект")
    if allowed is not None and (extra := value.keys() - set(allowed.split())):
        raise ValueError(f"{path}: неизвестные поля {', '.join(sorted(extra))}")
    return value


def _list(value, path):
    if not isinstance(value, list):
        raise ValueError(f"{path}: ожидается массив")
    return value


def _int(value, path, minimum=0):
    if type(value) is not int:
        raise ValueError(f"{path}: ожидается целое число")
    if minimum is not None and value < minimum:
        raise ValueError(f"{path}: ожидается целое число от {minimum}")
    return value


def _id(value, path):
    if not isinstance(value, str) or not value.strip() or value != value.strip():
        raise ValueError(f"{path}: ожидается непустая строка без крайних пробелов")
    return value


def _records(data, name):
    return [(f"{name}[{index}]", item) for index, item in enumerate(_list(data.get(name), name))]


def _check_ids(items, path):
    ids = {item.id for item in items}
    if len(ids) != len(items):
        raise ValueError(f"{path}: идентификаторы должны быть уникальными")
    return ids


def _executor(value, path):
    data = _object(value, path, "id unavailable")
    unavailable = []
    for window in _list(data.get("unavailable", []), f"{path}.unavailable"):
        if not isinstance(window, list) or len(window) != 2:
            raise ValueError(f"{path}.unavailable: ожидается пара [начало, конец]")
        start = _int(window[0], f"{path}.unavailable.start")
        end = _int(window[1], f"{path}.unavailable.end", start + 1)
        unavailable.append((start, end))
    unavailable.sort()
    if any(left[1] > right[0] for left, right in zip(unavailable, unavailable[1:])):
        raise ValueError(f"{path}.unavailable: интервалы пересекаются")
    return Executor(_id(data.get("id"), f"{path}.id"), tuple(unavailable))


def _material(value, path):
    data = _object(value, path, "id initial_stock batches")
    batches = []
    for index, item in enumerate(_list(data.get("batches", []), f"{path}.batches")):
        batch_path = f"{path}.batches[{index}]"
        batch = _object(item, batch_path, "size cost lead_time")
        batches.append(Batch(
            _int(batch.get("size"), f"{batch_path}.size", 1),
            _int(batch.get("cost"), f"{batch_path}.cost"),
            _int(batch.get("lead_time"), f"{batch_path}.lead_time", 1),
        ))
    return Material(
        _id(data.get("id"), f"{path}.id"),
        _int(data.get("initial_stock", 0), f"{path}.initial_stock"),
        tuple(batches),
    )


def _order(value, path, horizon, default_executors, material_ids):
    data = _object(
        value, path, "id release duration deadline latest_finish required price prepayment "
        "rush_deadline rush_bonus rating_on_time rating_late materials executors",
    )
    release = _int(data.get("release", 0), f"{path}.release")
    deadline = _int(data.get("deadline", max(horizon, release)), f"{path}.deadline")
    price = _int(data.get("price"), f"{path}.price")
    prepayment = _int(data.get("prepayment", 0), f"{path}.prepayment")
    if prepayment > price:
        raise ValueError(f"{path}.prepayment: предоплата превышает цену")
    required = data.get("required", False)
    if type(required) is not bool:
        raise ValueError(f"{path}.required: ожидается true или false")
    allowed = _list(data.get("executors", list(default_executors)), f"{path}.executors")
    executors = tuple(_id(item, f"{path}.executors") for item in allowed)
    if len(set(executors)) != len(executors) or set(executors) - set(default_executors):
        raise ValueError(f"{path}.executors: ожидаются известные исполнители без повторов")
    requirements = _object(data.get("materials", {}), f"{path}.materials")
    if extra := requirements.keys() - material_ids:
        raise ValueError(f"{path}.materials: неизвестные материалы {', '.join(sorted(extra))}")
    return Order(
        id=_id(data.get("id"), f"{path}.id"),
        release=release,
        duration=_int(data.get("duration"), f"{path}.duration", 1),
        deadline=deadline,
        latest_finish=_int(data.get("latest_finish", max(horizon, release)), f"{path}.latest_finish", release),
        required=required,
        price=price,
        prepayment=prepayment,
        rush_deadline=_int(data.get("rush_deadline", deadline), f"{path}.rush_deadline"),
        rush_bonus=_int(data.get("rush_bonus", 0), f"{path}.rush_bonus"),
        rating_on_time=_int(data.get("rating_on_time", 1), f"{path}.rating_on_time", None),
        rating_late=_int(data.get("rating_late", 0), f"{path}.rating_late", None),
        materials={key: _int(amount, f"{path}.materials.{key}", 1) for key, amount in requirements.items()},
        executors=executors,
    )


def parse_scenario(value):
    data = _object(value, "сценарий", "horizon initial_cash credit executors materials orders")
    horizon = _int(data.get("horizon"), "horizon", 1)
    credit = _object(data.get("credit", {}), "credit", "limit interest_bps")
    executors = tuple(_executor(item, path) for path, item in _records(data, "executors"))
    _check_ids(executors, "executors")
    materials = tuple(_material(item, path) for path, item in _records(data, "materials"))
    material_ids = _check_ids(materials, "materials")
    executor_ids = tuple(item.id for item in executors)
    orders = tuple(
        _order(item, path, horizon, executor_ids, material_ids)
        for path, item in _records(data, "orders")
    )
    _check_ids(orders, "orders")
    return Scenario(
        horizon=horizon,
        initial_cash=_int(data.get("initial_cash"), "initial_cash"),
        credit_limit=_int(credit.get("limit", 0), "credit.limit"),
        interest_bps=_int(credit.get("interest_bps", 0), "credit.interest_bps"),
        executors=executors,
        materials=materials,
        orders=orders,
    )
