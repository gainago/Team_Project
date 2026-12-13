#include "simulator.hpp"
#include "common/travel.hpp"
#include "integration/export.hpp"
#include "integration/linker.hpp"
#include "journey.hpp"
#include <filesystem>
namespace trassa {
std::vector<Observer> place_observers(const RoadGraph &g, uint32_t cameras, std::mt19937_64 &rng,
                                      double detection) {
    // A pilot OD sample gives marginal flow weights for greedy maximum coverage.
    std::vector<double> flow(g.edges.size(), 0);
    std::vector<uint32_t> hubs;
    for (unsigned i = 0; i < 70; ++i)
        hubs.push_back(rng() % g.nodes.size());
    for (unsigned i = 0; i < 150; ++i) {
        auto route = g.path(hubs[rng() % hubs.size()], hubs[rng() % hubs.size()]);
        for (auto id : route)
            flow[id] += 1;
    }
    std::vector<Observer> out;
    std::unordered_set<uint64_t> covered;
    auto add = [&](uint64_t edge, const std::string &type, double p, double sigma, double radius,
                   const std::string &name, const std::string &format) {
        Point point;
        if (edge != no_road) {
            const auto &e = g.edges[edge];
            point = e.geometry[e.geometry.size() / 2];
        }
        uint32_t id = out.size() + 1;
        std::string code = (type == "camera"    ? "CAM-"
                            : type == "fuel"    ? "AZS-"
                            : type == "cell"    ? "BTS-"
                            : type == "transit" ? "ST-"
                            : type == "airport" ? "DME-"
                                                : "SHOP-") +
                           std::to_string(1000 + id);
        out.push_back({id, code, name, type, format,
                       type == "camera" ? "Центр организации движения"
                       : type == "cell" ? "Демо Телеком"
                                        : "Синтетический источник",
                       point, edge, p, sigma, 2.0,
                       static_cast<double>(static_cast<int>(rng() % 61) - 30),
                       type == "camera" ? 0.02 : 0.0, radius, true});
    };
    for (unsigned k = 0; k < std::min<size_t>(cameras, g.edges.size()); ++k) {
        uint64_t best = 0;
        double value = -1;
        for (const auto &e : g.edges) {
            if (covered.contains(e.id))
                continue;
            double score = flow[e.id] * (0.9) + 0.001 / (1 + e.id);
            if (score > value) {
                value = score;
                best = e.id;
            }
        }
        add(best, "camera", detection, 10, 45, "Камера · " + g.edges[best].name, "PostgreSQL");
        const auto &e = g.edges[best];
        for (const auto &x : g.edges)
            if (x.src == e.src || x.dst == e.dst || x.src == e.dst || x.dst == e.src)
                covered.insert(x.id);
        if (covered.size() == g.edges.size())
            break;
    }
    std::set<std::pair<int, int>> cell_grid;
    for (const auto &e : g.edges) {
        Point p = g.nodes[e.src].point;
        auto cell = std::make_pair(static_cast<int>(p.lat * 70), static_cast<int>(p.lon * 40));
        if (cell_grid.insert(cell).second)
            add(e.id, "cell", 0.40, 700, 1800,
                "Базовая станция " + std::to_string(cell_grid.size()), "Kafka / JSON");
    }
    bool real_pois = g.places.contains("pois");
    if (real_pois) {
        std::map<std::string, size_t> added;
        std::set<std::pair<int, int>> stop_grid;
        const std::map<std::string, size_t> limits{
            {"fuel", 40}, {"store", 60}, {"transit", 800}, {"airport", 3}};
        for (const auto &poi : g.places["pois"]) {
            std::string type = poi.at("type");
            if (!limits.contains(type) || added[type] >= limits.at(type))
                continue;
            Point point{poi.at("lat"), poi.at("lon")};
            auto near = g.nearest_edges(point, type == "airport" ? 3000 : 60, 1);
            if (near.empty())
                continue;
            double accuracy = type == "airport" ? 1000 : type == "store" ? 30 : 20;
            double radius = type == "airport" ? 3000 : type == "store" ? 180 : 120;
            if (type == "transit") {
                // Keep a spatial sample across the polygon, excluding metro stations.
                bool station = std::any_of(
                    g.metro.stations.begin(), g.metro.stations.end(), [&](const auto &s) {
                        return poi.at("name") == s.name || meters(point, s.point) < 30;
                    });
                if (station || meters(point, g.nodes[g.nearest_node(point)].point) > radius ||
                    !stop_grid.emplace(int(point.lat * 250), int(point.lon * 150)).second)
                    continue;
            }
            add(near.front().first, type, type == "airport" ? .98 : .87, accuracy, radius,
                poi.at("name"),
                type == "fuel"      ? "CSV ;"
                : type == "transit" ? "CSV ,"
                : type == "store"   ? "JSON Lines"
                                    : "JSON · рейс / пассажиры");
            out.back().point = point;
            ++added[type];
        }
    } else {
        // Tiny generated networks used by unit tests have no external reference data.
        for (unsigned i = 0; i < 6; ++i) {
            add(rng() % g.edges.size(), "fuel", .87, 15, 90, "АЗС · тестовый полигон", "CSV ;");
            add(rng() % g.edges.size(), "store", .65, 30, 150, "Магазин · тестовый полигон",
                "JSON Lines");
            add(rng() % g.edges.size(), "transit", .88, 20, 80, "Остановка · тестовый полигон",
                "CSV ,");
        }
        add(0, "airport", .98, 100, 500, "Аэропорт · тестовый полигон", "JSON");
    }
    for (size_t i = 0; i < g.metro.stations.size(); ++i) {
        const auto &station = g.metro.stations[i];
        add(no_road, "transit", 1, 5, 15, "Метро · " + station.name, "CSV ,");
        auto &gate = out.back();
        gate.point = station.point;
        gate.station = static_cast<int>(i);
        gate.sigma_t = gate.skew_s = 0;
    }
    return out;
}
std::shared_ptr<Dataset> simulate(const RoadGraph &g, const MappingEngine &mapping,
                                  const SimConfig &c, const std::string &key, Progress progress,
                                  std::stop_token stop) {
    auto start_clock = std::chrono::steady_clock::now();
    auto d = std::make_shared<Dataset>();
    d->config = c;
    d->start = parse_time(c.date + "T00:00:00+03:00");
    d->end = d->start + int64_t(c.days) * 86400000;
    // Route choices, detection trials and measurement errors must not change
    // each other's random sequence when a single model parameter is adjusted.
    std::mt19937_64 rng(c.seed), detector(uint64_t(c.seed) + 1), noise(uint64_t(c.seed) + 2);
    auto error = [&](double sigma) {
        return sigma * c.noise * std::normal_distribution<double>()(noise);
    };
    auto uniform = [&]() { return std::generate_canonical<double, 53>(rng); };
    auto normal = [&](double mean, double sd) {
        return sd == 0 ? mean : std::normal_distribution<double>(mean, sd)(rng);
    };
    progress(0.02, "Пилотный поток и размещение наблюдателей");
    d->observers = place_observers(g, c.cameras, rng, c.detection);
    struct CameraPass {
        size_t observer;
        double fraction;
    };
    std::vector<std::vector<CameraPass>> cameras(g.edges.size());
    std::vector<std::optional<size_t>> cells(g.edges.size());
    std::vector<size_t> gates(g.metro.stations.size());
    std::map<uint32_t, size_t> fuel_stations, stores, airports;
    for (size_t i = 0; i < d->observers.size(); ++i) {
        auto &s = d->observers[i];
        s.active_from = d->start;
        s.active_to = d->end;
        if (s.station >= 0)
            gates[s.station] = i;
        if (s.type == "fuel" || s.type == "store" || s.type == "airport") {
            auto node = g.nearest_node(s.point);
            if (meters(g.nodes[node].point, s.point) <= s.radius_m) {
                auto &places = s.type == "fuel"    ? fuel_stations
                               : s.type == "store" ? stores
                                                   : airports;
                places.emplace(node, i);
            }
        }
        if (s.type != "camera" && s.type != "cell")
            continue;
        for (auto [id, dist] : g.nearest_edges(s.point, s.radius_m, g.edges.size())) {
            const auto &e = g.edges[id];
            if (s.type == "camera") {
                const auto p = g.position_on_edge(s.point, id);
                cameras[id].push_back({i, p.offset_m / e.length});
            } else {
                const Point p = e.geometry[e.geometry.size() / 2];
                const auto current = cells[id];
                if (meters(p, s.point) <= s.radius_m &&
                    (!current || meters(p, s.point) < meters(p, d->observers[*current].point)))
                    cells[id] = i;
            }
        }
    }
    std::vector<uint32_t> homes, works, shops;
    auto allocate = [&](const std::string &key, size_t count, std::vector<uint32_t> &output) {
        if (g.places.contains(key) && !g.places[key].empty()) {
            std::vector<double> weights;
            for (const auto &p : g.places[key])
                weights.push_back(p.value("weight", 1.0));
            std::discrete_distribution<size_t> choose(weights.begin(), weights.end());
            for (size_t i = 0; i < count; ++i) {
                const auto &p = g.places[key][choose(rng)];
                output.push_back(g.nearest_node({p.at("lat"), p.at("lon")}));
            }
        } else
            for (size_t i = 0; i < count; ++i)
                output.push_back(rng() % g.nodes.size());
    };
    allocate("residential", 160, homes);
    allocate("employment", 55, works);
    for (auto [node, observer] : stores)
        shops.push_back(node);
    if (shops.empty())
        shops = works;
    progress(0.08, "Популяция: дом, занятость, транспорт и связки ID");
    for (uint32_t i = 0; i < c.agents; ++i) {
        Agent a;
        a.entity = 100001 + i;
        double r = uniform();
        int kind = r < 0.60 ? 0 : r < 0.79 ? 1 : r < 0.93 ? 2 : 3;
        a.kind = std::array<std::string, 4>{"worker", "student", "retired", "courier"}[kind];
        d->activity_counts[kind]++;
        a.home = homes[rng() % homes.size()];
        std::vector<double> attraction;
        for (auto place : works) {
            double distance = meters(g.nodes[a.home].point, g.nodes[place].point);
            attraction.push_back(1 / std::pow(1 + distance / 3500.0, 2));
        }
        a.work =
            works[std::discrete_distribution<size_t>(attraction.begin(), attraction.end())(rng)];
        a.owns_car = uniform() < c.car_share;
        for (int k = 0; k < 7; ++k)
            a.ids[k] = "SYN-" + std::to_string(k) + "-" + std::to_string(c.seed) + "-" +
                       std::to_string(a.entity);
        a.ids[0] = a.owns_car
                       ? "Т" + std::to_string(100 + i % 900) + "РС" + std::to_string(100 + i / 900)
                       : "";
        for (int k = 0; k < 7; ++k) {
            if (a.ids[k].empty())
                continue;
            d->truth_identity[pseudonym(a.ids[k], key)] = a.entity;
            if (k == 1 || uniform() < 0.70)
                d->identity[pseudonym(a.ids[k], key)] = a.entity;
        }
        d->agents.push_back(std::move(a));
    }
    JourneyPlanner planner(g, d->observers, c.max_transfers, rng);
    std::vector<Traveller> people;
    for (const auto &a : d->agents)
        people.push_back({a.home, d->start, a.owns_car ? std::optional(a.home) : std::nullopt});
    std::unordered_set<uint64_t> seen;
    std::vector<uint32_t> last_cell(c.agents, 0);
    std::vector<int64_t> last_cell_time(c.agents, 0);
    uint32_t trip = 0;
    auto add_trip = [&](uint32_t agent, uint32_t to, int64_t at, const std::string &activity) {
        const auto &a = d->agents[agent];
        auto start = people[agent];
        start.available = std::max(start.available, at);
        if (start.available >= d->end)
            return;
        auto journey = planner.plan(start, to, activity == "fuel");
        if (!journey || journey->end.available >= d->end)
            return;
        people[agent] = journey->end;
        people[agent].available += (activity == "fuel"       ? 15
                                    : activity == "delivery" ? 10
                                                             : 30) *
                                   60000;

        ++trip;
        auto capture = [&](size_t wi, int64_t when, size_t step, const char *validation = "") {
            const auto &s = d->observers[wi];
            if (!s.active(when) || !std::bernoulli_distribution(s.p_detect)(detector))
                return;
            const auto &trace = journey->steps[step];
            const auto offset_ms = std::llround((error(s.sigma_t) + s.skew_s) * 1000);
            Json raw = mapping.native_record(a, s, when + offset_ms, noise);
            if (s.type == "camera")
                raw["speed_kmh"] =
                    std::round(speed_kmh(trace.mode, g.edges[trace.edge].speed, trace.enter) * 10) /
                    10;
            if (s.type == "transit") {
                raw["mode"] = s.station >= 0 ? "metro" : "bus";
                raw["validation"] = validation;
                if (s.station >= 0)
                    raw["station"] = s.station;
            }
            const auto native =
                std::to_string(trip) + ":" + std::to_string(step) + ":" + validation;
            try {
                auto o = mapping.apply(raw, s, native);
                if (o.ts_ms < d->start || o.ts_ms >= d->end)
                    return;
                if (s.type == "cell") {
                    const auto &shape = g.edges[trace.edge].geometry;
                    const auto p = shape[shape.size() / 2];
                    o.lat = p.lat + error(0.0008);
                    o.lon = p.lon + error(0.0014);
                } else if (s.station < 0) {
                    o.lat += error(s.sigma_m / 111195);
                    o.lon += error(s.sigma_m / 62000);
                }
                mapping.enrich(o, g, d->identity);
                if (!seen.insert(o.obs_id).second)
                    return;
                if (s.type == "cell") {
                    last_cell[agent] = s.id;
                    last_cell_time[agent] = when;
                }
                d->source_counts[o.source_id - 1]++;
                d->observations.push_back(std::move(o));
            } catch (const std::exception &err) {
                d->rejected.push_back({{"source", s.code}, {"reason", err.what()}, {"raw", raw}});
            }
        };
        auto &steps = journey->steps;
        for (size_t i = 0; i < steps.size(); ++i) {
            auto &step = steps[i];
            step.agent = a.entity;
            step.trip = trip;
            d->truth.push_back(step);
            if (step.mode == TravelMode::Metro) {
                // A line change inside the paid area does not create another gate event.
                if (i == 0 || steps[i - 1].mode != TravelMode::Metro)
                    capture(gates.at(step.from_node), step.enter, i, "entry");
                if (i + 1 == steps.size() || steps[i + 1].mode != TravelMode::Metro)
                    capture(gates.at(step.to_node), step.exit, i, "exit");
                continue;
            }
            if (step.mode == TravelMode::Bus && (i == 0 || steps[i - 1].leg != step.leg))
                capture(planner.bus_observer(step.from_node), step.enter, i, "boarding");
            // Plate detections and purchases are attributable only to the driver.
            // A taxi passenger's phone remains observable independently of the vehicle.
            if (step.mode == TravelMode::Car) {
                for (auto [wi, fraction] : cameras[step.edge]) {
                    const auto &camera = d->observers[wi];
                    if (i && steps[i - 1].leg == step.leg &&
                        meters(g.nodes[step.from_node].point, camera.point) <= camera.radius_m)
                        continue; // One trial per continuous passage through coverage.
                    capture(wi, step.enter + std::llround((step.exit - step.enter) * fraction), i);
                }
                if (activity == "fuel" && i + 1 == steps.size())
                    capture(fuel_stations.at(to), step.exit, i);
            }
            const auto cell = cells[step.edge];
            const auto middle = step.enter + (step.exit - step.enter) / 2;
            if (cell && (last_cell[agent] != d->observers[*cell].id ||
                         middle - last_cell_time[agent] >= 120000))
                capture(*cell, middle, i);
        }
        if (activity == "shop" && stores.contains(to))
            capture(stores.at(to), journey->end.available, steps.size() - 1);
        if (activity == "airport" && airports.contains(to))
            capture(airports.at(to), journey->end.available, steps.size() - 1);
    };
    const auto airport =
        airports.empty() ? g.nearest_node({55.414, 37.900}) : airports.begin()->first;
    progress(0.12, "Суточные цепочки и пересадки");
    for (uint32_t day = 0; day < c.days; ++day) {
        std::tm tm{};
        const int64_t base = d->start + int64_t(day) * 86400000;
        time_t dt = (base + 10800000) / 1000;
        gmtime_r(&dt, &tm);
        const bool weekend = c.scenario == "weekend" || tm.tm_wday == 0 || tm.tm_wday == 6;
        for (uint32_t i = 0; i < d->agents.size(); ++i) {
            if (stop.stop_requested())
                throw std::runtime_error("Генерация отменена");
            if (i % 100 == 0)
                progress(0.12 + 0.76 * (day + double(i) / c.agents) / c.days,
                         "Поездки и наблюдения за сутки " + std::to_string(day + 1) + " / " +
                             std::to_string(c.days));
            const auto &a = d->agents[i];
            auto at = [&](double hour) {
                return base + static_cast<int64_t>(std::clamp(hour, 0.1, 23.9) * 3600000);
            };
            double airport_p = c.scenario == "airport" ? 0.04 : 0.003;
            if (uniform() < airport_p) {
                add_trip(i, airport, at(normal(6, 1.2)), "airport");
                add_trip(i, a.home, at(normal(20, 1)), "home");
            } else if (a.kind == "courier") {
                for (int k = 0; k < 6; ++k)
                    add_trip(i, works[rng() % works.size()], at(8 + k * 1.8 + normal(0, 0.2)),
                             "delivery");
                add_trip(i, a.home, at(21), "home");
            } else if (!weekend && a.kind != "retired") {
                double depart =
                    normal(c.scenario == "rush" ? 8.2 : 8.0, a.kind == "student" ? 0.4 : 0.7);
                if (a.owns_car && !fuel_stations.empty() && uniform() < .12) {
                    // Pick a nearby station along the commute, never a random remote stop.
                    auto origin = g.nodes[people[i].node].point;
                    auto work = g.nodes[a.work].point;
                    double best = meters(origin, work) + 3000;
                    std::optional<uint32_t> fuel;
                    for (auto [node, observer] : fuel_stations) {
                        auto p = g.nodes[node].point;
                        auto via = meters(origin, p) + meters(p, work);
                        if (via < best && node != people[i].node) {
                            best = via;
                            fuel = node;
                        }
                    }
                    if (fuel)
                        add_trip(i, *fuel, at(depart - .5), "fuel");
                }
                add_trip(i, a.work, at(depart), "work");
                if (uniform() < 0.45) {
                    uint32_t shop = shops[rng() % shops.size()];
                    add_trip(i, shop, at(normal(17.7, 0.7)), "shop");
                    add_trip(i, a.home, at(normal(19.3, 0.4)), "home");
                } else
                    add_trip(i, a.home, at(normal(18, 0.9)), "home");
            } else if (uniform() < 0.75) {
                uint32_t shop = shops[rng() % shops.size()];
                add_trip(i, shop, at(normal(11, 1.2)), "shop");
                add_trip(i, a.home, at(normal(15, 0.8)), "home");
            }
        }
    }
    progress(0.90, "Индексы наблюдений и контроль идемпотентности");
    std::sort(d->truth.begin(), d->truth.end(), [](const auto &a, const auto &b) {
        return a.enter < b.enter || (a.enter == b.enter && a.agent < b.agent);
    });
    std::sort(d->observations.begin(), d->observations.end(), [](const auto &a, const auto &b) {
        return a.ts_ms < b.ts_ms || (a.ts_ms == b.ts_ms && a.obs_id < b.obs_id);
    });
    infer_identity_links(*d);
    uint64_t fingerprint = 0;
    for (size_t i = 0; i < d->observations.size(); ++i) {
        const auto &o = d->observations[i];
        d->by_entity[o.entity_id].push_back(i);
        for (auto edge : o.edge_candidates)
            d->by_edge[edge].push_back(i);
        fingerprint ^= stable_id(std::to_string(o.obs_id) + ":" + std::to_string(o.ts_ms));
    }
    d->fingerprint = std::to_string(fingerprint);
    d->duration_s =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start_clock).count();
    progress(0.98, "Сохранение воспроизводимого эксперимента");
    return d;
}
void save_dataset(const Dataset &d, const std::string &dir) {
    std::filesystem::create_directories(dir);
    std::filesystem::create_directories(dir + "/raw");
    for (uint32_t source = 1; source <= 6; ++source) {
        auto file = export_native(d, source);
        std::ofstream(dir + "/raw/" + file.filename) << file.body;
    }
    std::ofstream(dir + "/config.json") << config_json(d.config).dump(2);
    std::ofstream(dir + "/manifest.json") << Json{
        {"fingerprint", d.fingerprint},
        {"observations", d.observations.size()},
        {"events", d.truth.size()},
        {"generated_at", iso_time(std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::system_clock::now().time_since_epoch())
                                      .count())}}.dump(2);
}
} // namespace trassa
