#include "route.hpp"
#include "timed_path.hpp"

#include <limits>
#include <queue>
#include <regex>
#include <tuple>

namespace trassa {
namespace {
constexpr double infinity = std::numeric_limits<double>::infinity();
constexpr size_t no_edge = std::numeric_limits<size_t>::max();
constexpr size_t candidates_per_point = 5, labels_per_state = 3;
enum class Mode { Walk, Car, Stop };
enum class Graph { Walk, FastCar, ShortCar, Detour };

const char *name(Mode mode) {
    return mode == Mode::Walk ? "walk" : mode == Mode::Car ? "car" : "stop";
}

struct Source {
    double accuracy, confidence;
};

const std::map<std::string, Source> sources{
    {"manual", {25, .92}},  {"camera", {18, .95}}, {"cell", {380, .60}},    {"fuel", {65, .88}},
    {"transit", {45, .85}}, {"store", {80, .80}},  {"airport", {150, .85}},
};

struct Evidence {
    Point point;
    int64_t time;
    std::string source;
    double confidence, accuracy;
    std::optional<double> p_detect;
    size_t input_index;
};

std::vector<Evidence> read(const Json &input, std::vector<Observer> &misses) {
    if (!input.is_array() || input.size() < 2 || input.size() > 60)
        throw std::invalid_argument("Укажите от 2 до 60 наблюдений");
    static const std::regex timestamp(
        R"(^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(\.[0-9]{1,3})?(Z|[+-][0-9]{2}:[0-9]{2})$)");
    std::vector<Evidence> out;
    for (size_t index = 0; index < input.size(); ++index) {
        const auto &row = input[index];
        const Point point{row.at("lat").get<double>(), row.at("lon").get<double>()};
        if (!std::isfinite(point.lat) || !std::isfinite(point.lon) || std::abs(point.lat) > 90 ||
            std::abs(point.lon) > 180)
            throw std::invalid_argument("Широта должна быть от −90 до 90, долгота от −180 до 180");
        const auto time = row.at("at").get<std::string>();
        if (time.size() > 29 || !std::regex_match(time, timestamp))
            throw std::invalid_argument("Укажите время ISO 8601 с часовым поясом");
        auto source = row.value("source", std::string("manual"));
        const auto defaults = sources.find(source);
        if (defaults == sources.end())
            throw std::invalid_argument("Неизвестный тип наблюдения");
        const double probability = row.value("p_detect", 1.);
        if (!std::isfinite(probability) || probability < 0 || probability > 1)
            throw std::invalid_argument("Вероятность обнаружения должна быть от 0 до 1");
        if (!row.value("detected", true)) {
            if (source != "camera" && source != "manual")
                throw std::invalid_argument("Для зоны выберите камеру или общий источник");
            const auto until = row.value("until", "");
            if (until.size() > 29 || !std::regex_match(until, timestamp))
                throw std::invalid_argument("Укажите конец работы источника с часовым поясом");
            Observer zone;
            zone.point = point;
            zone.type = source;
            zone.radius_m = row.value("radius_m", 0.);
            zone.p_detect = probability;
            zone.active_from = parse_time(time);
            zone.active_to = parse_time(until);
            if (!row.contains("p_detect") || !std::isfinite(zone.radius_m) || zone.radius_m < 1 ||
                zone.radius_m > 5000 || zone.active_from >= zone.active_to)
                throw std::invalid_argument(
                    "Для зоны нужны вероятность, радиус 1–5000 м и интервал работы");
            misses.push_back(std::move(zone));
            continue;
        }
        const auto confidence = row.value("confidence", defaults->second.confidence);
        const auto accuracy = row.value("accuracy_m", defaults->second.accuracy);
        if (!std::isfinite(confidence) || confidence < 0 || confidence > 1)
            throw std::invalid_argument("Уверенность должна быть от 0 до 1");
        if (!std::isfinite(accuracy) || accuracy < 5 || accuracy > 2000)
            throw std::invalid_argument("Погрешность должна быть от 5 до 2000 метров");
        out.push_back({point, parse_time(time), std::move(source), confidence, accuracy,
                       row.contains("p_detect") ? std::optional(probability) : std::nullopt,
                       index});
    }
    if (out.size() < 2)
        throw std::invalid_argument("Нужны хотя бы две точки с обнаружением");
    std::stable_sort(out.begin(), out.end(),
                     [](const auto &a, const auto &b) { return a.time < b.time; });
    return out;
}

struct Arc {
    size_t edge = no_edge;
    bool reverse{};
    uint32_t from(const RoadGraph &g) const {
        return reverse ? g.edges[edge].dst : g.edges[edge].src;
    }
    uint32_t to(const RoadGraph &g) const {
        return reverse ? g.edges[edge].src : g.edges[edge].dst;
    }
};
// Free-flow lower bound for cached trees. Evaluate the selected arcs at the actual time below.
double lower_bound_s(const Edge &e, double distance, Mode mode) {
    return mode == Mode::Walk ? distance / 1.5 : distance * 3.6 / std::max(e.speed, 5.0);
}
struct PathLabel {
    double distance = infinity, time = infinity;
    Arc previous;
};
Mode mode_of(Graph graph) {
    return graph == Graph::Walk ? Mode::Walk : Mode::Car;
}

class Search {
  public:
    explicit Search(const RoadGraph &g) : g_(g), walk_(g.nodes.size()), car_(g.nodes.size()) {
        for (const auto &edge : g.edges) {
            if (walkable(edge)) {
                walk_[edge.src].push_back({edge.id, false});
                if (!edge.bidirectional)
                    walk_[edge.dst].push_back({edge.id, true});
            }
            if (driveable(edge))
                car_[edge.src].push_back({edge.id, false});
        }
    }

    std::vector<Arc> path(Graph graph, uint32_t from, uint32_t to) {
        if (graph == Graph::Detour) {
            const auto key = std::pair{from, to};
            if (const auto it = detours_.find(key); it != detours_.end())
                return it->second;
            std::vector<Arc> arcs;
            for (const auto id : g_.alternative_path(from, to))
                arcs.push_back({id, false});
            detours_.emplace(key, arcs);
            return arcs;
        }
        const auto &labels = tree(graph, from);
        std::vector<Arc> reverse;
        while (from != to && labels[to].previous.edge != no_edge) {
            reverse.push_back(labels[to].previous);
            to = reverse.back().from(g_);
        }
        return {reverse.rbegin(), reverse.rend()};
    }

  private:
    const RoadGraph &g_;
    std::map<std::pair<uint32_t, uint32_t>, std::vector<Arc>> detours_;
    std::vector<std::vector<Arc>> walk_, car_;
    std::array<std::unordered_map<uint32_t, std::vector<PathLabel>>, 3> trees_;

    const std::vector<PathLabel> &tree(Graph graph, uint32_t from) {
        auto &cache = trees_[static_cast<size_t>(graph)];
        if (const auto i = cache.find(from); i != cache.end())
            return i->second;
        if (cache.size() >= 128)
            cache.clear();
        const auto mode = mode_of(graph);
        const auto &network = mode == Mode::Walk ? walk_ : car_;
        auto metric = [graph](const PathLabel &label) {
            return graph == Graph::FastCar ? label.time : label.distance;
        };
        std::vector<PathLabel> labels(g_.nodes.size());
        using Item = std::pair<double, uint32_t>;
        std::priority_queue<Item, std::vector<Item>, std::greater<Item>> queue;
        labels[from] = {0, 0, {}};
        queue.push({0, from});
        while (!queue.empty()) {
            const auto [cost, u] = queue.top();
            queue.pop();
            if (cost != metric(labels[u]))
                continue;
            for (const auto arc : network[u]) {
                const auto &edge = g_.edges[arc.edge];
                const auto v = arc.to(g_);
                PathLabel next{labels[u].distance + edge.length,
                               labels[u].time + lower_bound_s(edge, edge.length, mode), arc};
                if (metric(next) < metric(labels[v])) {
                    labels[v] = next;
                    queue.push({metric(next), v});
                }
            }
        }
        return cache.emplace(from, std::move(labels)).first->second;
    }
};

struct Candidate {
    EdgePosition position;
    double snap_distance, cost;
};

std::vector<Candidate> candidates(const RoadGraph &g, const Evidence &point) {
    std::vector<Candidate> out;
    if (point.confidence == 0)
        return out;
    const auto near = g.nearest_edges(point.point, std::clamp(point.accuracy * 3, 35., 2000.), 60);
    for (const auto &[id, distance] : near) {
        if (out.size() == candidates_per_point)
            break;
        // A two-way link is indexed in both directions. Keep one position for the two arcs.
        const auto canonical = g.edges[id].reversed ? id - 1 : id;
        if (std::any_of(out.begin(), out.end(),
                        [&](const auto &other) { return other.position.edge == canonical; }))
            continue;
        const auto position = g.position_on_edge(point.point, canonical);
        const double difference = std::round(distance * 100) / 100 / point.accuracy;
        const double observed =
            -std::log(point.confidence) - std::log(std::max(1e-9, point.p_detect.value_or(1.)));
        out.push_back({position, distance, observed + .5 * difference * difference});
    }
    return out;
}

struct Leg {
    Mode mode = Mode::Stop;
    std::shared_ptr<const TimedPath> shape;
    double distance{}, time{}, cost{}, missed{}, continuing{}, continuing_car{};
};

void apply_misses(Leg &leg, const std::vector<Observer> &zones, int64_t from, int64_t to) {
    for (const auto &zone : zones) {
        if (zone.type == "camera" && leg.mode != Mode::Car)
            continue;
        const auto &points = leg.shape->points;
        const double loss = miss_loss(zone, points, from, to, leg.time, leg.shape->offsets);
        leg.missed += loss;
        if (loss && zone.active_from < from && meters(zone.point, points.front()) <= zone.radius_m)
            (zone.type == "camera" ? leg.continuing_car : leg.continuing) += loss;
    }
    leg.cost += leg.missed;
}

double movement_cost(Mode mode, double length, double direct, double time, double elapsed) {
    const double excess = std::max(0., length - direct) / std::max(60., direct);
    const double slack = std::max(0., elapsed - time);
    const double prior = mode == Mode::Walk ? .20 + .22 * std::log1p(length / 700)
                                            : .46 + .50 * std::exp(-length / 550);
    return prior + .33 * excess + .21 * std::log1p(slack / (40 + .45 * time));
}

std::optional<Leg> moving(const RoadGraph &g, Search &search, const Candidate &a,
                          const Candidate &b, Graph graph, double straight, int64_t from,
                          int64_t to, const std::vector<Observer> &zones) {
    const auto &start = g.edges[a.position.edge], &end = g.edges[b.position.edge];
    const auto mode = mode_of(graph);
    const auto vehicle = mode == Mode::Walk ? TravelMode::Walk : TravelMode::Car;
    const auto allowed = mode == Mode::Walk ? walkable : driveable;
    const double elapsed = (to - from) / 1000.;
    if (!allowed(start) || !allowed(end) || elapsed <= 0 ||
        (mode == Mode::Walk && straight > elapsed * speed_kmh(vehicle, 0, from) / 3.6))
        return {};
    std::optional<Leg> best;
    const int first = static_cast<int>(a.position.segment);
    const int last = static_cast<int>(b.position.segment);
    for (const bool flip_a : {false, true}) {
        if (flip_a && mode == Mode::Car && !start.bidirectional)
            continue;
        const Arc initial{start.id, flip_a};
        for (const bool flip_b : {false, true}) {
            if (flip_b && mode == Mode::Car && !end.bidirectional)
                continue;
            const Arc final{end.id, flip_b};
            const bool direct = initial.edge == final.edge && flip_a == flip_b &&
                                (flip_a ? a.position.offset_m >= b.position.offset_m
                                        : a.position.offset_m <= b.position.offset_m);
            auto shape = std::make_shared<TimedPath>(a.position.point);
            if (direct) {
                if (graph == Graph::Detour)
                    continue;
                shape->traverse(start, flip_a ? first : first + 1, flip_a ? last + 1 : last, flip_a,
                                b.position.point, vehicle, from);
            } else {
                const auto u = initial.to(g), v = final.from(g);
                const auto middle = search.path(graph, u, v);
                if (middle.empty() && (u != v || graph == Graph::Detour))
                    continue;
                shape->traverse(start, flip_a ? first : first + 1,
                                flip_a ? 0 : int(start.geometry.size()) - 1, flip_a,
                                g.nodes[u].point, vehicle, from);
                for (const auto arc : middle) {
                    const auto &e = g.edges[arc.edge];
                    const int back = static_cast<int>(e.geometry.size()) - 1;
                    shape->traverse(e, arc.reverse ? back : 0, arc.reverse ? 0 : back, arc.reverse,
                                    g.nodes[arc.to(g)].point, vehicle, from);
                    if (shape->offsets.back() > elapsed + .001)
                        break;
                }
                if (shape->offsets.back() > elapsed + .001)
                    continue;
                shape->traverse(end, flip_b ? int(end.geometry.size()) - 1 : 0,
                                flip_b ? last + 1 : last, flip_b, b.position.point, vehicle, from);
            }
            const auto time = shape->offsets.back();
            if (time > elapsed + .001 || shape->distance < .01)
                continue;
            Leg leg{mode, shape, shape->distance, time,
                    movement_cost(mode, shape->distance, straight, time, elapsed)};
            apply_misses(leg, zones, from, to);
            if (!best || leg.cost < best->cost)
                best = std::move(leg);
        }
    }
    return best;
}

std::vector<Leg> transitions(const RoadGraph &g, Search &search, const Candidate &a,
                             const Candidate &b, int64_t from, int64_t to,
                             const std::string &profile, const std::vector<Observer> &zones,
                             bool diversify) {
    std::vector<Leg> out;
    const auto direct = meters(a.position.point, b.position.point);
    if (direct <= (from == to ? 2 : 25)) {
        Leg stop{Mode::Stop, std::make_shared<TimedPath>(a.position.point), 0, 0,
                 .05 + std::pow(direct / 13, 2)};
        apply_misses(stop, zones, from, to);
        out.push_back(std::move(stop));
    }
    auto consider = [&](Graph graph) {
        auto leg = moving(g, search, a, b, graph, direct, from, to, zones);
        if (leg && std::none_of(out.begin(), out.end(), [&](const Leg &existing) {
                return existing.mode == leg->mode && existing.shape->ids == leg->shape->ids;
            }))
            out.push_back(std::move(*leg));
    };
    if (profile != "car")
        consider(Graph::Walk);
    if (profile != "walk") {
        consider(Graph::FastCar);
        consider(Graph::ShortCar);
        if (diversify || std::any_of(out.begin(), out.end(), [](const Leg &leg) {
                return leg.mode == Mode::Car && leg.missed > 0;
            }))
            consider(Graph::Detour);
    }
    return out;
}

struct Ref {
    size_t row{}, candidate{}, mode{}, rank{};
};
struct Label {
    double cost{};
    Ref previous;
    Leg leg;
};
constexpr size_t first_point = 3;
using State = std::array<std::vector<Label>, 3>;
using Matrix = std::vector<std::vector<State>>;

void retain(std::vector<Label> &list, Label value) {
    const auto before = std::upper_bound(list.begin(), list.end(), value.cost,
                                         [](double cost, const Label &l) { return cost < l.cost; });
    if (before == list.end() && list.size() == labels_per_state)
        return;
    list.insert(before, std::move(value));
    if (list.size() > labels_per_state)
        list.pop_back();
}

Json feature(const Leg &leg, const Evidence &from, const Evidence &to) {
    Json props = {{"mode", name(leg.mode)},
                  {"distance_m", leg.distance},
                  {"duration_s", leg.time},
                  {"elapsed_s", (to.time - from.time) / 1000.},
                  {"from_ms", from.time},
                  {"to_ms", to.time},
                  {"from_index", from.input_index},
                  {"to_index", to.input_index},
                  {"inferred", true},
                  {"miss_loss", leg.missed}};
    if (leg.mode == Mode::Stop)
        return {{"type", "Feature"},
                {"geometry",
                 {{"type", "Point"}, {"coordinates", coordinate(leg.shape->points.front())}}},
                {"properties", std::move(props)}};
    Json coords = Json::array();
    for (const auto p : leg.shape->points)
        coords.push_back(coordinate(p));
    props["edge_ids"] = leg.shape->ids;
    return {{"type", "Feature"},
            {"geometry", {{"type", "LineString"}, {"coordinates", std::move(coords)}}},
            {"properties", std::move(props)}};
}

struct Result {
    Json route;
    std::vector<std::pair<Mode, PathSamples>> shape;
};
Result assemble(const std::vector<Evidence> &points,
                const std::vector<std::vector<Candidate>> &options, const Matrix &matches, Ref ref,
                double loss) {
    std::vector<const Candidate *> selected(points.size(), nullptr);
    std::vector<std::pair<Ref, Label>> route;
    selected[ref.row] = &options[ref.row][ref.candidate];
    while (ref.mode != first_point) {
        const auto &label = matches[ref.row][ref.candidate][ref.mode][ref.rank];
        route.push_back({ref, label});
        ref = label.previous;
        selected[ref.row] = &options[ref.row][ref.candidate];
    }
    std::reverse(route.begin(), route.end());
    Json anchors = Json::array(), features = Json::array();
    double length = 0, time = 0, stationary = 0, missed = 0;
    std::vector<std::pair<Mode, PathSamples>> shape;
    for (size_t i = 0; i < points.size(); ++i) {
        const auto &point = points[i];
        const auto *candidate = selected[i];
        Json row = {{"input_index", point.input_index},
                    {"ts", iso_time(point.time)},
                    {"ts_ms", point.time},
                    {"lat", point.point.lat},
                    {"lon", point.point.lon},
                    {"source", point.source},
                    {"confidence", point.confidence},
                    {"accuracy_m", point.accuracy},
                    {"used", candidate != nullptr}};
        if (point.p_detect)
            row["p_detect"] = *point.p_detect;
        if (candidate) {
            const auto &p = candidate->position.point;
            row["snapped_lat"] = p.lat;
            row["snapped_lon"] = p.lon;
            row["snap_distance_m"] = candidate->snap_distance;
        } else
            row["reason"] = point.confidence == 0 ? "Уверенность равна нулю"
                            : options[i].empty()  ? "Нет дороги в зоне поиска"
                                                  : "Точка ухудшает согласованность маршрута";
        anchors.push_back(std::move(row));
    }
    for (const auto &[current, label] : route) {
        const auto &from = label.previous;
        const auto &leg = label.leg;
        length += leg.distance;
        time += leg.time;
        if (leg.mode == Mode::Stop)
            stationary += (points[current.row].time - points[from.row].time) / 1000.;
        missed += leg.missed;
        auto item = feature(leg, points[from.row], points[current.row]);
        shape.emplace_back(leg.mode, PathSamples(leg.shape->points, leg.distance));
        features.push_back(std::move(item));
    }
    return {{{"score", loss},
             {"used", route.size() + 1},
             {"distance_m", length},
             {"duration_s", time},
             {"miss_loss", missed},
             {"stationary_s", stationary},
             {"anchors", std::move(anchors)},
             {"geojson", feature_collection(std::move(features))}},
            std::move(shape)};
}
} // namespace

Json reconstruct_evidence(const RoadGraph &g, const Json &input, const std::string &profile) {
    if (profile != "auto" && profile != "walk" && profile != "car")
        throw std::invalid_argument("Режим движения: auto, walk или car");
    std::vector<Observer> misses;
    const auto points = read(input, misses);
    const size_t n = points.size();
    std::vector<std::vector<Candidate>> options(n);
    std::vector<double> penalty(n + 1, 0);
    std::vector<int> pinned(n + 1, 0);
    Matrix matches(n);
    for (size_t i = 0; i < n; ++i) {
        options[i] = candidates(g, points[i]);
        if (options[i].empty() && points[i].confidence == 1)
            return {{"error", "У обязательного наблюдения №" +
                                  std::to_string(points[i].input_index + 1) +
                                  " нет дороги в зоне поиска"}};
        matches[i].resize(options[i].size());
        pinned[i + 1] = pinned[i] + (points[i].confidence == 1);
        penalty[i + 1] = penalty[i] - std::log1p(-std::min(.99, points[i].confidence));
    }

    Search search(g);
    std::vector<std::pair<double, Ref>> finals;
    for (size_t i = 1; i < n; ++i) {
        for (size_t j = 0; j < i; ++j) {
            if (pinned[j + 1] != pinned[i])
                continue;
            const double skipped = penalty[i] - penalty[j + 1];
            for (size_t a = 0; a < options[j].size(); ++a) {
                const auto &start = options[j][a];
                const auto &prior = matches[j][a];
                if (pinned[j] && std::all_of(prior.begin(), prior.end(),
                                             [](const auto &c) { return c.empty(); }))
                    continue;
                for (size_t b = 0; b < options[i].size(); ++b) {
                    const auto &end = options[i][b];
                    for (const auto &leg : transitions(g, search, start, end, points[j].time,
                                                       points[i].time, profile, misses, n == 2)) {
                        const auto mode = static_cast<size_t>(leg.mode);
                        auto &destination = matches[i][b][mode];
                        const double added = skipped + leg.cost + end.cost;
                        if (!pinned[j])
                            retain(destination,
                                   {penalty[j] + start.cost + added, {j, a, first_point, 0}, leg});
                        for (size_t m = 0; m < prior.size(); ++m) {
                            const double change =
                                (m != mode && m != static_cast<size_t>(Mode::Stop) &&
                                 leg.mode != Mode::Stop)
                                    ? .22
                                    : 0;
                            // A waypoint within a covered area does not start another passage.
                            auto next = leg;
                            const double overlap =
                                leg.continuing +
                                (m == static_cast<size_t>(Mode::Car) ? leg.continuing_car : 0.);
                            next.missed = std::max(0., leg.missed - overlap);
                            for (size_t r = 0; r < prior[m].size(); ++r)
                                retain(destination, {prior[m][r].cost + added + change - overlap,
                                                     {j, a, m, r},
                                                     next});
                        }
                    }
                }
            }
        }
        if (pinned[n] != pinned[i + 1])
            continue;
        for (size_t c = 0; c < matches[i].size(); ++c)
            for (size_t m = 0; m < matches[i][c].size(); ++m)
                for (size_t r = 0; r < matches[i][c][m].size(); ++r)
                    finals.push_back(
                        {matches[i][c][m][r].cost + penalty[n] - penalty[i + 1], {i, c, m, r}});
    }
    if (finals.empty())
        return {{"error", "Нет согласованного маршрута по двум или более наблюдениям. Проверьте "
                          "время, погрешность и обязательные точки."}};

    std::stable_sort(finals.begin(), finals.end(),
                     [](const auto &a, const auto &b) { return a.first < b.first; });
    std::vector<decltype(Result::shape)> shapes;
    Json variants = Json::array();
    for (const auto &[score, ref] : finals) {
        auto choice = assemble(points, options, matches, ref, score);
        const auto same = [&](const auto &prior) {
            return std::equal(prior.begin(), prior.end(), choice.shape.begin(), choice.shape.end(),
                              [](const auto &a, const auto &b) {
                                  return a.first == b.first && a.second.similar(b.second);
                              });
        };
        if (std::none_of(shapes.begin(), shapes.end(), same)) {
            shapes.push_back(std::move(choice.shape));
            variants.push_back(std::move(choice.route));
        }
        if (variants.size() == 3)
            break;
    }
    auto best = variants.front();
    best["mode"] = "manual";
    best["model"] = "evidence";
    best["traffic_model"] = "synthetic";
    best["profile"] = profile;
    best["variants"] = std::move(variants);
    return best;
}
} // namespace trassa
