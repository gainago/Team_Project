#include "route.hpp"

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
enum class Graph { Walk, FastCar, ShortCar };

const char *name(Mode mode) {
    return mode == Mode::Walk ? "walk" : mode == Mode::Car ? "car" : "stop";
}

struct Source {
    double accuracy, confidence;
};

const std::map<std::string, Source> sources{
    {"manual", {25, .92}}, {"camera", {18, .95}}, {"cell", {380, .60}},
    {"fuel", {65, .88}}, {"transit", {45, .85}}, {"store", {80, .80}}, {"airport", {150, .85}},
};

struct Evidence {
    Point point;
    int64_t time;
    std::string source;
    double confidence, accuracy;
    size_t input_index;
};

std::vector<Evidence> read(const Json &input) {
    if (!input.is_array() || input.size() < 2 || input.size() > 60)
        throw std::invalid_argument("Укажите от 2 до 60 наблюдений");
    static const std::regex timestamp(
        R"(^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(\.[0-9]{1,3})?(Z|[+-][0-9]{2}:[0-9]{2})$)");
    std::vector<Evidence> out;
    for (const auto &row : input) {
        const Point point{row.at("lat").get<double>(), row.at("lon").get<double>()};
        if (!std::isfinite(point.lat) || !std::isfinite(point.lon) ||
            std::abs(point.lat) > 90 || std::abs(point.lon) > 180)
            throw std::invalid_argument("Широта должна быть от −90 до 90, долгота от −180 до 180");
        const auto time = row.at("at").get<std::string>();
        if (time.size() > 29 || !std::regex_match(time, timestamp))
            throw std::invalid_argument("Укажите время ISO 8601 с часовым поясом");
        auto source = row.value("source", std::string("manual"));
        const auto defaults = sources.find(source);
        if (defaults == sources.end())
            throw std::invalid_argument("Неизвестный тип наблюдения");
        const auto confidence = row.value("confidence", defaults->second.confidence);
        const auto accuracy = row.value("accuracy_m", defaults->second.accuracy);
        if (!std::isfinite(confidence) || confidence < 0 || confidence > 1)
            throw std::invalid_argument("Уверенность должна быть от 0 до 1");
        if (!std::isfinite(accuracy) || accuracy < 5 || accuracy > 2000)
            throw std::invalid_argument("Погрешность должна быть от 5 до 2000 метров");
        out.push_back({point, parse_time(time), std::move(source), confidence, accuracy, out.size()});
    }
    std::stable_sort(out.begin(), out.end(), [](const auto &a, const auto &b) { return a.time < b.time; });
    return out;
}

bool walkable(const Edge &e) {
    return e.road_class != "motorway" && e.road_class != "motorway_link" &&
           e.road_class != "trunk" && e.road_class != "trunk_link";
}
bool driveable(const Edge &e) {
    return e.road_class != "footway" && e.road_class != "steps" && e.road_class != "path" &&
           e.road_class != "pedestrian" && e.road_class != "cycleway" && e.road_class != "bridleway";
}

struct Arc {
    size_t edge = no_edge;
    bool reverse{};
    uint32_t from(const RoadGraph &g) const { return reverse ? g.edges[edge].dst : g.edges[edge].src; }
    uint32_t to(const RoadGraph &g) const { return reverse ? g.edges[edge].src : g.edges[edge].dst; }
};
double seconds(const Edge &e, double distance, Mode mode) {
    return mode == Mode::Walk ? distance / 1.5 : distance * 3.6 / std::max(e.speed, 5.0);
}
struct PathLabel {
    double distance = infinity, time = infinity;
    Arc previous;
};
Mode mode_of(Graph graph) { return graph == Graph::Walk ? Mode::Walk : Mode::Car; }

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

    PathLabel distance(Graph graph, uint32_t from, uint32_t to) {
        return tree(graph, from)[to];
    }
    std::vector<Arc> path(Graph graph, uint32_t from, uint32_t to) {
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
                               labels[u].time + seconds(edge, edge.length, mode), arc};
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
        if (std::any_of(out.begin(), out.end(), [&](const auto &other) {
                return other.position.edge == canonical;
            }))
            continue;
        const auto position = g.position_on_edge(point.point, canonical);
        const double difference = std::round(distance * 100) / 100 / point.accuracy;
        out.push_back({position, distance, -std::log(point.confidence) + .5 * difference * difference});
    }
    return out;
}

struct Leg {
    Mode mode = Mode::Stop;
    Graph graph = Graph::Walk;
    Arc first, last;
    bool direct{};
    double distance{}, time{}, cost{};
};

double movement_cost(Mode mode, double length, double direct, double time, double elapsed) {
    const double excess = std::max(0., length - direct) / std::max(60., direct);
    const double slack = std::max(0., elapsed - time);
    const double prior = mode == Mode::Walk ? .20 + .22 * std::log1p(length / 700)
                                           : .46 + .50 * std::exp(-length / 550);
    return prior + .33 * excess + .21 * std::log1p(slack / (40 + .45 * time));
}

std::optional<Leg> moving(const RoadGraph &g, Search &search, const Candidate &a, const Candidate &b,
                          Graph graph, double straight, double elapsed) {
    const auto &start = g.edges[a.position.edge], &end = g.edges[b.position.edge];
    const auto mode = mode_of(graph);
    const auto allowed = mode == Mode::Walk ? walkable : driveable;
    if (!allowed(start) || !allowed(end) || elapsed <= 0 ||
        (mode == Mode::Walk && straight > elapsed * 1.5))
        return {};
    std::optional<Leg> best;
    for (const bool flip_a : {false,true}) {
        if (flip_a && mode == Mode::Car && !start.bidirectional)
            continue;
        const Arc first{start.id, flip_a};
        const double a_offset = flip_a ? start.length - a.position.offset_m : a.position.offset_m;
        for (const bool flip_b : {false,true}) {
            if (flip_b && mode == Mode::Car && !end.bidirectional)
                continue;
            const Arc last{end.id, flip_b};
            const double b_offset = flip_b ? end.length - b.position.offset_m : b.position.offset_m;
            const bool direct = first.edge == last.edge && first.reverse == last.reverse && a_offset <= b_offset;
            const double tail = start.length - a_offset;
            const auto middle = direct ? PathLabel{0, 0, {}} : search.distance(graph, first.to(g), last.from(g));
            const double length = direct ? b_offset - a_offset : tail + middle.distance + b_offset;
            const double time = direct ? seconds(start, length, mode)
                                       : seconds(start, tail, mode) + middle.time + seconds(end, b_offset, mode);
            if (time > elapsed + .001 || length < .01)
                continue;
            const double cost = movement_cost(mode, length, straight, time, elapsed);
            if (!best || cost < best->cost)
                best = Leg{mode, graph, first, last, direct, length, time, cost};
        }
    }
    return best;
}

std::vector<Leg> transitions(const RoadGraph &g, Search &search, const Candidate &a, const Candidate &b,
                             double elapsed, const std::string &profile) {
    std::vector<Leg> out;
    const auto direct = meters(a.position.point, b.position.point);
    if (direct <= (elapsed == 0 ? 2 : 25))
        out.push_back({Mode::Stop, Graph::Walk, {}, {}, false, 0, 0, .05 + std::pow(direct / 13, 2)});
    if (profile != "car")
        if (auto leg = moving(g, search, a, b, Graph::Walk, direct, elapsed))
            out.push_back(*leg);
    if (profile != "walk") {
        auto fast = moving(g, search, a, b, Graph::FastCar, direct, elapsed);
        auto short_leg = moving(g, search, a, b, Graph::ShortCar, direct, elapsed);
        if (fast)
            out.push_back(*fast);
        if (short_leg && (!fast || std::abs(short_leg->time - fast->time) > .01 ||
                          std::abs(short_leg->distance - fast->distance) > .01))
            out.push_back(*short_leg);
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

void append_position(Json &coords, Point p) {
    auto item = coordinate(p);
    if (coords.empty() || coords.back() != item)
        coords.push_back(std::move(item));
}
void append_range(Json &coords, const Edge &edge, int begin, int end, bool reverse) {
    if (reverse) {
        for (int k = begin; k >= end; --k)
            append_position(coords, edge.geometry[k]);
    } else {
        for (int k = begin; k <= end; ++k)
            append_position(coords, edge.geometry[k]);
    }
}

Json feature(const RoadGraph &g, Search &search, const Candidate &a, const Candidate &b,
             const Leg &leg, const Evidence &from, const Evidence &to) {
    Json props = {{"mode", name(leg.mode)}, {"distance_m", leg.distance}, {"duration_s", leg.time},
                  {"elapsed_s", (to.time - from.time) / 1000.}, {"from_ms", from.time}, {"to_ms", to.time},
                  {"from_index", from.input_index}, {"to_index", to.input_index}, {"inferred", true}};
    if (leg.mode == Mode::Stop) {
        return {{"type","Feature"}, {"geometry", {{"type","Point"}, {"coordinates", coordinate(a.position.point)}}},
                {"properties",std::move(props)}};
    }
    Json coords = Json::array(), ids = Json::array({leg.first.edge});
    append_position(coords, a.position.point);
    const auto &begin = g.edges[leg.first.edge], &end = g.edges[leg.last.edge];
    const auto a_segment = static_cast<int>(a.position.segment), b_segment = static_cast<int>(b.position.segment);
    if (leg.direct) {
        if (leg.first.reverse)
            append_range(coords, begin, a_segment, b_segment + 1, true);
        else
            append_range(coords, begin, a_segment + 1, b_segment, false);
    } else {
        if (leg.first.reverse)
            append_range(coords, begin, a_segment, 0, true);
        else
            append_range(coords, begin, a_segment + 1, static_cast<int>(begin.geometry.size()) - 1, false);
        for (const auto arc : search.path(leg.graph, leg.first.to(g), leg.last.from(g))) {
            const auto &edge = g.edges[arc.edge];
            const int last = static_cast<int>(edge.geometry.size()) - 1;
            append_range(coords, edge, arc.reverse ? last : 0, arc.reverse ? 0 : last, arc.reverse);
            ids.push_back(arc.edge);
        }
        if (leg.last.reverse)
            append_range(coords, end, static_cast<int>(end.geometry.size()) - 1, b_segment + 1, true);
        else
            append_range(coords, end, 0, b_segment, false);
        ids.push_back(leg.last.edge);
    }
    append_position(coords, b.position.point);
    if (coords.size() == 1)
        coords.push_back(coords.front());
    props["edge_ids"] = std::move(ids);
    return {{"type","Feature"}, {"geometry", {{"type","LineString"}, {"coordinates", std::move(coords)}}},
            {"properties",std::move(props)}};
}

struct Result {
    Json route;
    std::vector<int64_t> shape;
};
Result assemble(const RoadGraph &g, Search &search, const std::vector<Evidence> &points,
                const std::vector<std::vector<Candidate>> &options, const Matrix &matches,
                Ref ref, double loss) {
    std::vector<const Candidate *> selected(points.size(), nullptr);
    std::vector<std::pair<Ref, Label>> route;
    selected[ref.row] = &options[ref.row][ref.candidate];
    while (ref.mode != first_point) {
        const auto &label = matches[ref.row][ref.candidate][ref.mode][ref.rank];
        route.push_back({ref,label});
        ref = label.previous;
        selected[ref.row] = &options[ref.row][ref.candidate];
    }
    std::reverse(route.begin(), route.end());
    Json anchors = Json::array(), features = Json::array();
    double length = 0, time = 0, stationary = 0;
    std::vector<int64_t> shape;
    for (size_t i = 0; i < points.size(); ++i) {
        const auto &point = points[i];
        const auto *candidate = selected[i];
        Json row = {{"input_index", point.input_index}, {"ts", iso_time(point.time)}, {"ts_ms", point.time},
                    {"lat",point.point.lat}, {"lon",point.point.lon}, {"source",point.source},
                    {"confidence",point.confidence}, {"accuracy_m",point.accuracy}, {"used",candidate != nullptr}};
        if (candidate) {
            const auto &p = candidate->position.point;
            row["snapped_lat"] = p.lat;
            row["snapped_lon"] = p.lon;
            row["snap_distance_m"] = candidate->snap_distance;
        } else
            row["reason"] = point.confidence == 0 ? "Уверенность равна нулю"
                            : options[i].empty() ? "Нет дороги в зоне поиска"
                                                 : "Точка ухудшает согласованность маршрута";
        anchors.push_back(std::move(row));
    }
    for (const auto &[current,label] : route) {
        const auto &from = label.previous;
        const auto &leg = label.leg;
        length += leg.distance;
        time += leg.time;
        if (leg.mode == Mode::Stop)
            stationary += (points[current.row].time - points[from.row].time) / 1000.;
        auto item = feature(g, search, *selected[from.row], *selected[current.row], leg,
                            points[from.row], points[current.row]);
        shape.insert(shape.end(), {static_cast<int64_t>(leg.mode), points[from.row].time, points[current.row].time});
        const auto &coords = item["geometry"]["coordinates"];
        auto record = [&](const Json &p) {
            shape.push_back(std::llround(p[0].get<double>() * 1e5));
            shape.push_back(std::llround(p[1].get<double>() * 1e5));
        };
        if (leg.mode == Mode::Stop)
            record(coords);
        else
            for (const auto &p : coords)
                record(p);
        features.push_back(std::move(item));
    }
    return {{{"score", loss}, {"used", route.size() + 1}, {"distance_m",length}, {"duration_s",time},
             {"stationary_s",stationary}, {"anchors",std::move(anchors)},
             {"geojson",feature_collection(std::move(features))}},
            std::move(shape)};
}
} // namespace

Json reconstruct_evidence(const RoadGraph &g, const Json &input, const std::string &profile) {
    if (profile != "auto" && profile != "walk" && profile != "car")
        throw std::invalid_argument("Режим движения: auto, walk или car");
    const auto points = read(input);
    const size_t n = points.size();
    std::vector<std::vector<Candidate>> options(n);
    std::vector<double> penalty(n + 1, 0);
    std::vector<int> pinned(n + 1, 0);
    Matrix matches(n);
    for (size_t i = 0; i < n; ++i) {
        options[i] = candidates(g, points[i]);
        if (options[i].empty() && points[i].confidence == 1)
            return {{"error", "У обязательного наблюдения №" + std::to_string(points[i].input_index + 1) +
                                  " нет дороги в зоне поиска"}};
        matches[i].resize(options[i].size());
        pinned[i + 1] = pinned[i] + (points[i].confidence == 1);
        penalty[i + 1] = penalty[i] - std::log1p(-std::min(.99,points[i].confidence));
    }

    Search search(g);
    std::vector<std::pair<double,Ref>> finals;
    for (size_t i = 1; i < n; ++i) {
        for (size_t j = 0; j < i; ++j) {
            if (pinned[j + 1] != pinned[i])
                continue;
            const double skipped = penalty[i] - penalty[j + 1];
            const double elapsed = (points[i].time - points[j].time) / 1000.;
            for (size_t a = 0; a < options[j].size(); ++a) {
                const auto &start = options[j][a];
                const auto &prior = matches[j][a];
                if (pinned[j] && std::all_of(prior.begin(), prior.end(), [](const auto &c) { return c.empty(); }))
                    continue;
                for (size_t b = 0; b < options[i].size(); ++b) {
                    const auto &end = options[i][b];
                    for (const auto &leg : transitions(g, search, start, end, elapsed, profile)) {
                        const auto mode = static_cast<size_t>(leg.mode);
                        auto &destination = matches[i][b][mode];
                        const double added = skipped + leg.cost + end.cost;
                        if (!pinned[j])
                            retain(destination,{penalty[j] + start.cost + added, {j,a,first_point,0}, leg});
                        for (size_t m = 0; m < prior.size(); ++m) {
                            const double change = (m != mode && m != static_cast<size_t>(Mode::Stop) &&
                                                   leg.mode != Mode::Stop) ? .22 : 0;
                            for (size_t r = 0; r < prior[m].size(); ++r)
                                retain(destination,{prior[m][r].cost + added + change, {j,a,m,r}, leg});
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
                    finals.push_back({matches[i][c][m][r].cost + penalty[n] - penalty[i + 1], {i,c,m,r}});
    }
    if (finals.empty())
        return {{"error", "Нет согласованного маршрута по двум или более наблюдениям. Проверьте время, погрешность и обязательные точки."}};

    std::stable_sort(finals.begin(), finals.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    std::set<std::vector<int64_t>> shapes;
    Json variants = Json::array();
    for (const auto &[score, ref] : finals) {
        auto choice = assemble(g, search, points, options, matches, ref, score);
        if (shapes.insert(std::move(choice.shape)).second)
            variants.push_back(std::move(choice.route));
        if (variants.size() == 3)
            break;
    }
    auto best = variants.front();
    best["mode"] = "manual";
    best["model"] = "evidence";
    best["profile"] = profile;
    best["variants"] = std::move(variants);
    return best;
}
} // namespace trassa
