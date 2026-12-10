#include "simulator.hpp"
#include "integration/export.hpp"
#include "integration/linker.hpp"
#include <filesystem>
#include <queue>
#include <sstream>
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
        const auto &e = g.edges[edge];
        Point point = e.geometry[e.geometry.size() / 2];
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
        const std::map<std::string, size_t> limits{
            {"fuel", 40}, {"store", 60}, {"transit", 60}, {"airport", 3}};
        for (const auto &poi : g.places["pois"]) {
            std::string type = poi.at("type");
            if (added[type] >= limits.at(type))
                continue;
            Point point{poi.at("lat"), poi.at("lon")};
            auto near = g.nearest_edges(point, type=="airport"?5000:500, 1);
            if (near.empty())
                continue;
            double accuracy = type == "airport" ? 1000 : type == "store" ? 30 : 20;
            double radius = type == "airport" ? 3000 : type == "store" ? 180 : 120;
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
    std::mt19937_64 rng(c.seed);
    auto uniform = [&]() { return std::generate_canonical<double, 53>(rng); };
    auto normal = [&](double mean, double sd) {
        return std::normal_distribution<double>(mean, sd)(rng);
    };
    progress(0.02, "Пилотный поток и размещение наблюдателей");
    d->observers = place_observers(g, c.cameras, rng, c.detection);
    std::vector<std::vector<size_t>> watchers(g.edges.size());
    for (size_t i = 0; i < d->observers.size(); ++i) {
        const auto &s = d->observers[i];
        auto near = g.nearest_edges(s.point, s.radius_m, s.type == "cell" ? g.edges.size() : 12);
        for (auto [edge, dist] : near)
            watchers[edge].push_back(i);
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
    for (const auto &o : d->observers)
        if (o.type == "store")
            shops.push_back(g.nearest_node(o.point));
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
        a.mode = uniform() < c.car_share ? "car" : uniform() < 0.8 ? "transit" : "walk";
        for (int k = 0; k < 7; ++k)
            a.ids[k] = "SYN-" + std::to_string(k) + "-" + std::to_string(c.seed) + "-" +
                       std::to_string(a.entity);
        a.ids[0] = "Т" + std::to_string(100 + i % 900) + "РС" +
                   std::to_string(
                       100 + i / 900); // Deliberately synthetic plate series, not a real person.
        for (int k = 0; k < 7; ++k) {
            d->truth_identity[pseudonym(a.ids[k], key)] = a.entity;
            if (k == 1 || uniform() < 0.70)
                d->identity[pseudonym(a.ids[k], key)] = a.entity;
        }
        d->agents.push_back(std::move(a));
    }
    struct Trip {
        uint32_t agent;
        std::vector<uint64_t> path;
        std::string activity, mode;
    };
    struct Event {
        int64_t t;
        uint32_t trip, pos;
        uint64_t order;
        bool operator>(const Event &b) const {
            return t > b.t || (t == b.t && order > b.order);
        }
    };
    std::vector<Trip> trips;
    std::priority_queue<Event, std::vector<Event>, std::greater<Event>> q;
    uint64_t order = 0;
    std::vector<int64_t> available(c.agents, d->start);
    std::vector<uint32_t> fuels;
    for (const auto &o : d->observers)
        if (o.type == "fuel")
            fuels.push_back(g.nearest_node(o.point));
    auto add_trip = [&](uint32_t agent, uint32_t from, uint32_t to, int64_t t,
                        const std::string &activity) {
        auto path = g.path(from, to);
        if (path.empty())
            return;
        const auto &agent_data = d->agents[agent];
        double distance = g.path_length(path);
        std::string mode = distance < 2000 ? "walk" : agent_data.mode == "car" ? "car" : "transit";
        t = std::max(t, available[agent]);
        double upper_duration = 0;
        for (auto id : path) {
            const auto &e = g.edges[id];
            double speed = mode == "walk"      ? 4.8 * .9
                           : mode == "transit" ? std::min(e.speed, 35.0) * .54
                                               : e.speed * .54;
            upper_duration += e.length / (speed / 3.6);
        }
        available[agent] = t + static_cast<int64_t>(upper_duration * 1000) +
                           (activity == "fuel"       ? 15
                            : activity == "delivery" ? 10
                                                     : 30) *
                               60000;
        auto index = trips.size();
        trips.push_back({agent, std::move(path), activity, mode});
        q.push({t, static_cast<uint32_t>(index), 0, order++});
    };
    progress(0.12, "Суточные цепочки активностей и дорожные маршруты");
    for (uint32_t day = 0; day < c.days; ++day) {
        std::tm tm{};
        time_t dt = (d->start + int64_t(day) * 86400000 + 10800000) / 1000;
        gmtime_r(&dt, &tm);
        bool weekend = c.scenario == "weekend" || tm.tm_wday == 0 || tm.tm_wday == 6;
        for (uint32_t i = 0; i < d->agents.size(); ++i) {
            if (stop.stop_requested())
                throw std::runtime_error("Генерация отменена");
            const auto &a = d->agents[i];
            const int64_t base = d->start + int64_t(day) * 86400000;
            auto at = [&](double hour) {
                return base + static_cast<int64_t>(std::clamp(hour, 0.1, 23.9) * 3600000);
            };
            double airport_p = c.scenario == "airport" ? 0.04 : 0.003;
            if (uniform() < airport_p) {
                uint32_t air = g.nearest_node({55.414, 37.900});
                add_trip(i, a.home, air, at(normal(6, 1.2)), "airport");
                add_trip(i, air, a.home, at(normal(20, 1)), "home");
                continue;
            }
            if (a.kind == "courier") {
                uint32_t prev = a.home;
                for (int k = 0; k < 6; ++k) {
                    uint32_t next = works[rng() % works.size()];
                    add_trip(i, prev, next, at(8 + k * 1.8 + normal(0, 0.2)), "delivery");
                    prev = next;
                }
                add_trip(i, prev, a.home, at(21), "home");
            } else if (!weekend && a.kind != "retired") {
                double depart =
                    normal(c.scenario == "rush" ? 8.2 : 8.0, a.kind == "student" ? 0.4 : 0.7);
                if (a.mode == "car" && !fuels.empty() && uniform() < .12) {
                    auto fuel = fuels[rng() % fuels.size()];
                    add_trip(i, a.home, fuel, at(depart - .5), "fuel");
                    add_trip(i, fuel, a.work, at(depart), "work");
                } else
                    add_trip(i, a.home, a.work, at(depart), "work");
                if (uniform() < 0.45) {
                    uint32_t shop = shops[rng() % shops.size()];
                    add_trip(i, a.work, shop, at(normal(17.7, 0.7)), "shop");
                    add_trip(i, shop, a.home, at(normal(19.3, 0.4)), "home");
                } else
                    add_trip(i, a.work, a.home, at(normal(18, 0.9)), "home");
            } else if (uniform() < 0.75) {
                uint32_t shop = shops[rng() % shops.size()];
                add_trip(i, a.home, shop, at(normal(11, 1.2)), "shop");
                add_trip(i, shop, a.home, at(normal(15, 0.8)), "home");
            }
        }
        progress(0.12 + 0.20 * (day + 1) / c.days,
                 "Планирование суток " + std::to_string(day + 1) + " / " + std::to_string(c.days));
    }
    size_t processed = 0;
    const size_t expected =
        std::accumulate(trips.begin(), trips.end(), size_t(0),
                        [](size_t n, const Trip &t) { return n + t.path.size(); });
    std::unordered_set<uint64_t> seen;
    std::vector<uint32_t> last_cell(c.agents, 0);
    std::vector<int64_t> last_cell_time(c.agents, 0);
    while (!q.empty()) {
        if (stop.stop_requested())
            throw std::runtime_error("Генерация отменена");
        Event ev = q.top();
        q.pop();
        const auto &trip = trips[ev.trip];
        const auto &a = d->agents[trip.agent];
        const auto &e = g.edges[trip.path[ev.pos]];
        double hour = std::fmod((ev.t - d->start) / 3600000.0, 24.0);
        double congestion = (hour >= 7 && hour < 10) || (hour >= 17 && hour < 20) ? 0.60 : 0.92;
        double speed = trip.mode == "walk"      ? 4.8
                       : trip.mode == "transit" ? std::min(e.speed, 35.0) * congestion
                                                : e.speed * congestion;
        speed *= 0.9 + uniform() * 0.2;
        int64_t exit = ev.t + static_cast<int64_t>(e.length / (speed / 3.6) * 1000);
        d->truth.push_back({a.entity, e.id, ev.t, exit});
        size_t closest_cell = std::numeric_limits<size_t>::max();
        double closest_distance = 1e30;
        Point edge_point = e.geometry[e.geometry.size() / 2];
        for (auto wi : watchers[e.id])
            if (d->observers[wi].type == "cell") {
                double dist = meters(edge_point, d->observers[wi].point);
                if (dist < closest_distance) {
                    closest_distance = dist;
                    closest_cell = wi;
                }
            }
        for (auto wi : watchers[e.id]) {
            const auto &s = d->observers[wi];
            if (s.type == "camera" && trip.mode != "car")
                continue;
            if (s.type == "transit" && trip.mode != "transit")
                continue;
            if (s.type == "fuel" &&
                (trip.mode != "car" || trip.activity != "fuel" || ev.pos + 3 < trip.path.size()))
                continue;
            if (s.type == "store" && (trip.activity != "shop" || ev.pos + 3 < trip.path.size()))
                continue;
            if (s.type == "airport" && (trip.activity != "airport" || ev.pos+1 != trip.path.size()))
                continue;
            if (s.type == "cell" &&
                (wi != closest_cell ||
                 (last_cell[trip.agent] == s.id && ev.t - last_cell_time[trip.agent] < 120000)))
                continue;
            double true_detect = std::clamp(s.p_detect * (0.85 + 0.3 * uniform()), 0.01, 1.0);
            if (uniform() > true_detect)
                continue;
            int64_t t = ev.t + (exit - ev.t) / 2 +
                        static_cast<int64_t>((normal(0, s.sigma_t * c.noise) + s.skew_s) * 1000);
            if (t < d->start || t >= d->end)
                continue;
            Json raw = mapping.native_record(a, s, t, rng);
            if (s.type == "camera")
                raw["speed_kmh"] = std::round(speed * 10) / 10;
            std::string native =
                std::to_string(ev.trip) + ":" + std::to_string(ev.pos) + ":" + std::to_string(s.id);
            try {
                auto o = mapping.apply(raw, s, native);
                if (s.type == "cell") {
                    Point p = e.geometry[e.geometry.size() / 2];
                    o.lat = p.lat + normal(0, 0.0008 * c.noise);
                    o.lon = p.lon + normal(0, 0.0014 * c.noise);
                } else {
                    o.lat += normal(0, s.sigma_m * c.noise / 111195);
                    o.lon += normal(0, s.sigma_m * c.noise / 62000);
                }
                mapping.enrich(o, g, d->identity);
                if (!seen.insert(o.obs_id).second)
                    continue;
                if (s.type == "cell") {
                    last_cell[trip.agent] = s.id;
                    last_cell_time[trip.agent] = ev.t;
                }
                d->source_counts[o.source_id - 1]++;
                d->observations.push_back(std::move(o));
            } catch (const std::exception &err) {
                d->rejected.push_back({{"source", s.code}, {"reason", err.what()}, {"raw", raw}});
            }
        }
        if (ev.pos + 1 < trip.path.size() && exit < d->end)
            q.push({exit, ev.trip, ev.pos + 1, order++});
        if (++processed % 5000 == 0)
            progress(0.33 + 0.55 * processed / std::max<size_t>(expected, 1),
                     "События движения: " + std::to_string(processed) + " / " +
                         std::to_string(expected));
    }
    progress(0.90, "Индексы наблюдений и контроль идемпотентности");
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
