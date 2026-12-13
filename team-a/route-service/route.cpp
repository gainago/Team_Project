#include "route.hpp"
#include "timed_path.hpp"

namespace trassa {
namespace {
constexpr int64_t long_gap_ms = 7200000;
constexpr size_t max_variants = 3;

struct Snap {
    EdgePosition position;
    uint32_t in, out;
    double loss;
};
struct Anchor {
    const Observation *obs;
    std::vector<Snap> options;
    std::string mode, validation;
    int station = -1;
};

Anchor anchor(const RoadGraph &g, const Observation &o) {
    Anchor a{&o, {}, o.meta.value("mode", ""), o.meta.value("validation", "")};
    // A positive reading and its spatial residual carry independent likelihoods.
    const double loss = -std::log(std::clamp<double>(o.p_detect, 1e-9, 1));
    if (a.mode == "metro") {
        a.station = o.meta.value("station", -1);
        if (a.station >= 0 && size_t(a.station) < g.metro.stations.size()) {
            const auto &s = g.metro.stations[a.station];
            a.options.push_back({{no_road, 0, 0, s.point}, s.node, s.node, loss});
        }
        return a;
    }
    const Point p{o.lat, o.lon};
    auto edges = o.edge_candidates;
    if (o.geom_kind == GeomKind::Zone && o.accuracy_m > 100 && !edges.empty()) {
        // A cell fix can be closer to a parallel street than to the travelled
        // carriageway. Keep some candidates from other streets within its uncertainty.
        std::set<std::string> roads;
        for (auto id : edges)
            roads.insert(g.edges.at(id).name);
        for (const auto &[id, distance] : g.nearest_edges(p, o.accuracy_m, 40)) {
            const auto &edge = g.edges[id];
            if (!roads.insert(edge.name).second)
                continue;
            edges.push_back(id);
            if (edge.bidirectional)
                edges.push_back(edge.reversed ? id - 1 : id + 1);
            if (edges.size() >= 10)
                break;
        }
    }
    for (auto id : edges) {
        const auto &edge = g.edges.at(id);
        const auto pos = g.position_on_edge(p, id);
        // A projection onto a junction can use any incident road in its legal direction.
        const auto in = pos.offset_m >= edge.length ? edge.dst : edge.src;
        const auto out = pos.offset_m <= 0 ? edge.src : edge.dst;
        const double residual = meters(p, pos.point) / std::max<double>(1, o.accuracy_m);
        a.options.push_back({pos, in, out, loss + .5 * residual * residual});
    }
    return a;
}

struct Leg {
    std::string mode;
    std::vector<Point> geometry;
    std::vector<uint64_t> edges;
    std::vector<std::string> lines;
    uint32_t transfers{};
    double distance{}, duration{}, loss{}, missed{}, continuing{};
    bool plate{};
};

// Clip both end roads to the actual observations. Only the part travelled can meet a camera.
std::optional<TimedPath> surface(const RoadGraph &g, const Snap &a, const Snap &b, int64_t start,
                                 const std::string &mode, bool alternative) {
    TimedPath path(a.position.point);
    const auto vehicle = mode == "bus" ? TravelMode::Bus : TravelMode::Car;
    auto travel = [&](uint64_t id, size_t begin, size_t end, Point endpoint) {
        path.traverse(g.edges[id], int(begin), int(end) - 1, false, endpoint, vehicle, start);
    };
    const auto &first = a.position, &last = b.position;
    if (first.edge != no_road && first.edge == last.edge && first.offset_m <= last.offset_m &&
        (a.in != a.out || b.in != b.out)) {
        if (alternative)
            return {};
        travel(first.edge, first.segment + 1, last.segment + 1, last.point);
    } else {
        const auto middle = alternative ? g.alternative_path(a.out, b.in) : g.path(a.out, b.in);
        if (middle.empty() && (alternative || a.out != b.in))
            return {};
        if (a.in != a.out) {
            const auto &edge = g.edges[first.edge];
            travel(first.edge, first.segment + 1, edge.geometry.size() - 1, edge.geometry.back());
        } else if (first.edge == no_road)
            path.append(g.nodes[a.out].point, speed_kmh(TravelMode::Walk, 0, start));
        for (auto id : middle) {
            const auto &edge = g.edges[id];
            travel(id, 1, edge.geometry.size() - 1, edge.geometry.back());
        }
        if (b.in != b.out)
            travel(last.edge, 1, last.segment + 1, last.point);
        else if (last.edge == no_road)
            path.append(last.point, speed_kmh(TravelMode::Walk, 0, start));
    }
    if (std::any_of(path.ids.begin(), path.ids.end(),
                    [&](auto id) { return !driveable(g.edges[id]); }))
        return {};
    return path;
}

struct Interval {
    const Anchor &a, &b;
    double elapsed;
    std::string mode;
    std::vector<const Observer *> cameras;
    bool plate{};

    Interval(const Dataset &d, const Anchor &a, const Anchor &b)
        : a(a), b(b), elapsed((b.obs->ts_ms - a.obs->ts_ms) / 1000.), mode("road") {
        const auto &p = *a.obs, &q = *b.obs;
        if (a.validation == "entry" || b.validation == "exit") {
            mode = "metro";
        } else if (a.mode == "bus" && a.validation == "boarding" && q.source_id != 1 &&
                   q.source_id != 2) {
            mode = "bus";
        } else if (a.mode.empty() && b.mode.empty() &&
                   (p.source_id == 1 || q.source_id == 1 || p.source_id == 2 || q.source_id == 2)) {
            // A linked plate or fuel receipt is evidence for a personal car.
            // Cell records alone cannot identify a private car or a taxi passenger.
            mode = "car";
            if (p.source_id != 1 && q.source_id != 1)
                return; // A receipt does not identify a plate observable by a camera.
            plate = true;
            for (const auto &s : d.observers) {
                if (s.type != "camera" || !s.enabled || s.p_detect <= 0 ||
                    s.active_from >= q.ts_ms || s.active_to <= p.ts_ms ||
                    (p.source_id == 1 && s.id == p.device_id) ||
                    (q.source_id == 1 && s.id == q.device_id))
                    continue;
                cameras.push_back(&s);
            }
        }
    }

    std::optional<Leg> connect(const RoadGraph &g, const Snap &from, const Snap &to,
                               bool alternative) const {
        Leg leg;
        std::vector<double> offsets;
        if (mode == "metro") {
            // A missing entrance or exit does not license a road path through the subway.
            if (alternative || a.validation != "entry" || b.validation != "exit" || a.station < 0 ||
                b.station < 0)
                return {};
            const auto path = g.metro.path(a.station, b.station);
            if (path.stations.size() < 2)
                return {};
            leg.mode = mode;
            leg.lines = path.lines;
            leg.transfers = path.transfers;
            leg.distance = path.distance_m;
            leg.duration = path.duration_s;
            for (auto station : path.stations)
                leg.geometry.push_back(g.metro.stations[station].point);
        } else {
            auto result = surface(g, from, to, a.obs->ts_ms, mode, alternative);
            if (!result)
                return {};
            leg.mode = mode;
            leg.plate = plate;
            leg.distance = result->distance;
            leg.geometry = std::move(result->points);
            leg.edges = std::move(result->ids);
            offsets = std::move(result->offsets);
            leg.duration = offsets.back();
        }
        // Timestamp jitter and the spatial uncertainty of the two observations.
        const double tolerance = 6 + (a.obs->accuracy_m + b.obs->accuracy_m) / 15.;
        if (leg.duration > elapsed + tolerance)
            return {};
        const double direct = meters(from.position.point, to.position.point);
        const double scale = std::max(80., .25 * direct + a.obs->accuracy_m + b.obs->accuracy_m);
        leg.loss = std::max(0., leg.distance - direct) / scale +
                   std::max(0., leg.duration - elapsed) / tolerance;
        for (const auto *s : cameras) {
            const auto loss =
                miss_loss(*s, leg.geometry, a.obs->ts_ms, b.obs->ts_ms, leg.duration, offsets);
            leg.missed += loss;
            if (loss && s->active_from < a.obs->ts_ms &&
                meters(s->point, leg.geometry.front()) <= s->radius_m)
                leg.continuing += loss;
        }
        leg.loss += leg.missed;
        return leg;
    }
};

// Keep several different geometries per state. Back references avoid copying entire tracks.
struct Label {
    double loss{};
    uint64_t shape{};
    size_t previous{}, rank{};
    std::shared_ptr<const Leg> leg;
    uint64_t roads{};
};
using Row = std::vector<std::vector<Label>>;
using Matrix = std::vector<Row>;

void retain(std::vector<Label> &labels, Label candidate) {
    const auto same = std::find_if(labels.begin(), labels.end(), [&](const Label &item) {
        return item.shape == candidate.shape || item.roads == candidate.roads;
    });
    if (same != labels.end()) {
        if (same->loss <= candidate.loss)
            return;
        labels.erase(same);
    }
    const auto at =
        std::upper_bound(labels.begin(), labels.end(), candidate.loss,
                         [](double loss, const Label &item) { return loss < item.loss; });
    labels.insert(at, std::move(candidate));
    if (labels.size() > max_variants)
        labels.pop_back();
}

void advance(const RoadGraph &g, const Interval &interval, const Row &prior, Row &next) {
    const auto &a = interval.a.options, &b = interval.b.options;
    double best = std::numeric_limits<double>::infinity();
    size_t best_a = 0, best_b = 0;
    std::vector<PathSamples> shapes;
    auto extend = [&](size_t i, size_t j, std::shared_ptr<const Leg> leg) {
        uint64_t part = 0;
        if (leg) {
            PathSamples sample(leg->geometry, leg->distance);
            const auto same = std::find_if(shapes.begin(), shapes.end(), [&](const auto &other) {
                return sample.similar(other);
            });
            part = 1 + (same - shapes.begin());
            if (same == shapes.end())
                shapes.push_back(sample);
        }
        const auto added = b[j].loss + (leg ? leg->loss : 0);
        for (size_t r = 0; r < prior[i].size(); ++r) {
            const auto &prev = prior[i][r];
            // Moving a cell projection along the same street can move the boundary
            // between two legs without changing the route drawn on the map.
            auto roads = prev.roads;
            auto last = prev.leg && !prev.leg->edges.empty() ? prev.leg->edges.back() : no_road;
            if (leg && !leg->edges.empty()) {
                for (auto id : leg->edges) {
                    if (id != last)
                        roads = roads * 1099511628211ULL ^ (id + 1);
                    last = id;
                }
            } else
                roads = roads * 1099511628211ULL ^ (no_road - part);
            // Adjacent transitions can describe the same passage through a camera zone.
            const auto overlap = leg && prev.leg && prev.leg->plate ? leg->continuing : 0.;
            auto scored = leg;
            if (overlap > 0) {
                auto adjusted = std::make_shared<Leg>(*leg);
                adjusted->missed = std::max(0., adjusted->missed - overlap);
                adjusted->loss -= overlap;
                scored = std::move(adjusted);
            }
            retain(next[j], {prev.loss + added - overlap, prev.shape * 1099511628211ULL ^ part, i,
                             r, std::move(scored), roads});
        }
    };
    for (size_t i = 0; i < a.size(); ++i) {
        if (prior[i].empty())
            continue;
        for (size_t j = 0; j < b.size(); ++j) {
            auto leg = interval.connect(g, a[i], b[j], false);
            if (!leg)
                continue;
            const auto loss = prior[i].front().loss + leg->loss + b[j].loss;
            if (loss < best) {
                best = loss;
                best_a = i;
                best_b = j;
            }
            extend(i, j, std::make_shared<Leg>(std::move(*leg)));
        }
    }
    if (!std::isfinite(best)) {
        // Keep the observations but leave the impossible interval explicitly unconnected.
        for (size_t i = 0; i < a.size(); ++i)
            for (size_t j = 0; j < b.size(); ++j)
                extend(i, j, nullptr);
    } else if (a[best_a].out != b[best_b].in) {
        // One additional search per interval bounds the cost on multi-day tracks.
        if (auto alt = interval.connect(g, a[best_a], b[best_b], true))
            extend(best_a, best_b, std::make_shared<Leg>(std::move(*alt)));
    }
}

Json describe(const RoadGraph &g, const Anchor &a, const Snap &snap) {
    const auto &o = *a.obs;
    Json row = {{"ts", iso_time(o.ts_ms)},
                {"ts_ms", o.ts_ms},
                {"lat", o.lat},
                {"lon", o.lon},
                {"source_id", o.source_id},
                {"device_id", o.device_id},
                {"accuracy_m", o.accuracy_m},
                {"p_detect", o.p_detect},
                {"confidence", o.confidence},
                {"snapped_lat", snap.position.point.lat},
                {"snapped_lon", snap.position.point.lon}};
    if (!a.mode.empty()) {
        row["mode"] = a.mode;
        row["validation"] = a.validation;
    }
    if (a.station >= 0)
        row["station"] = g.metro.stations[a.station].name;
    return row;
}

Json assemble(const RoadGraph &g, const std::vector<Anchor> &obs, const Matrix &matrix,
              const Label &final) {
    std::vector<size_t> selected(obs.size());
    std::vector<const Leg *> legs(obs.size());
    auto state = &final;
    for (size_t i = obs.size(); i-- > 0;) {
        selected[i] = state->previous;
        state = &matrix[i][selected[i]][state->rank];
        legs[i] = state->leg.get();
    }

    Json features = Json::array(), anchors = Json::array(), gaps = Json::array();
    std::set<uint64_t> all_edges;
    double total = 0, duration = 0, weighted = 0, missed = 0;
    size_t long_gaps = 0, unresolved = 0;
    for (size_t i = 0; i < obs.size(); ++i) {
        const auto &snap = obs[i].options[selected[i]];
        anchors.push_back(describe(g, obs[i], snap));
        if (obs.size() == 1 && snap.position.edge != no_road)
            all_edges.insert(snap.position.edge);
        if (!i)
            continue;
        const auto &from = *obs[i - 1].obs, &to = *obs[i].obs;
        const auto elapsed = (to.ts_ms - from.ts_ms) / 1000.;
        const auto leg = legs[i];
        const bool long_gap = to.ts_ms - from.ts_ms > long_gap_ms;
        const bool connected = leg && leg->geometry.size() >= 2 && leg->distance > 0;
        if (long_gap || !connected) {
            long_gaps += long_gap;
            unresolved += !connected;
            gaps.push_back({{"from_ms", from.ts_ms},
                            {"to_ms", to.ts_ms},
                            {"elapsed_s", elapsed},
                            {"resolved", connected},
                            {"duration_s", leg ? leg->duration : 0},
                            {"slack_s", std::max(0., elapsed - (leg ? leg->duration : 0))}});
        }
        if (!connected)
            continue;
        const double reliability =
            from.geom_kind == GeomKind::Zone || to.geom_kind == GeomKind::Zone ? .45 : .88;
        const double confidence = reliability * std::exp(-elapsed / 9000. - leg->missed);
        Json properties = {{"from_ms", from.ts_ms},
                           {"to_ms", to.ts_ms},
                           {"ts", iso_time(to.ts_ms)},
                           {"elapsed_s", elapsed},
                           {"duration_s", leg->duration},
                           {"distance_m", leg->distance},
                           {"confidence", confidence},
                           {"uncertain", long_gap || leg->duration > elapsed},
                           {"inferred", true},
                           {"mode", leg->mode},
                           {"edge_ids", leg->edges},
                           {"miss_loss", leg->missed}};
        if (leg->mode == "metro") {
            properties["lines"] = leg->lines;
            properties["transfers"] = leg->transfers;
        }
        Json coordinates = Json::array();
        for (auto p : leg->geometry)
            coordinates.push_back(coordinate(p));
        features.push_back(
            {{"type", "Feature"},
             {"properties", std::move(properties)},
             {"geometry", {{"type", "LineString"}, {"coordinates", std::move(coordinates)}}}});
        all_edges.insert(leg->edges.begin(), leg->edges.end());
        total += leg->distance;
        duration += leg->duration;
        weighted += leg->distance * confidence;
        missed += leg->missed;
    }
    return {{"geojson", feature_collection(std::move(features))},
            {"anchors", std::move(anchors)},
            {"edge_ids", all_edges},
            {"distance_m", total},
            {"duration_s", duration},
            {"score", final.loss},
            {"confidence", total ? weighted / total : 0},
            {"long_gaps", long_gaps},
            {"unresolved", unresolved},
            {"gaps", std::move(gaps)},
            {"miss_loss", missed}};
}
} // namespace

Json reconstruct(const Dataset &d, const RoadGraph &g, uint64_t entity, int64_t from, int64_t to) {
    std::vector<Anchor> obs;
    size_t rejected = 0;
    const auto it = d.by_entity.find(entity);
    if (it != d.by_entity.end()) {
        for (const auto idx : it->second) {
            const auto &o = d.observations[idx];
            if (o.ts_ms < from || o.ts_ms >= to)
                continue;
            if (o.geom_kind == GeomKind::Zone && !obs.empty() &&
                o.ts_ms - obs.back().obs->ts_ms < 60000)
                continue;
            auto current = anchor(g, o);
            if (current.options.empty())
                continue;
            // Do not turn a cell fix inside a confirmed subway ride into a surface waypoint.
            if (current.validation == "exit") {
                size_t first = obs.size();
                while (first > 0 && obs[first - 1].obs->geom_kind == GeomKind::Zone)
                    --first;
                if (first > 0 && obs[first - 1].validation == "entry")
                    obs.resize(first);
            }
            if (!obs.empty()) {
                const auto &prev = *obs.back().obs;
                const auto elapsed = (o.ts_ms - prev.ts_ms) / 1000.;
                const auto minimum =
                    meters({o.lat, o.lon}, {prev.lat, prev.lon}) - o.accuracy_m - prev.accuracy_m;
                if (elapsed < 0 ||
                    (current.mode != "metro" && (elapsed == 0 || minimum > elapsed * 55))) {
                    ++rejected;
                    continue;
                }
            }
            obs.push_back(std::move(current));
            if (obs.size() == 1800)
                break;
        }
    }

    Matrix matrix;
    matrix.reserve(obs.size());
    for (size_t i = 0; i < obs.size(); ++i) {
        auto &row = matrix.emplace_back(obs[i].options.size());
        if (!i) {
            for (size_t j = 0; j < row.size(); ++j)
                row[j].push_back({obs[i].options[j].loss, 0, 0, 0, nullptr});
        } else
            advance(g, Interval(d, obs[i - 1], obs[i]), matrix[i - 1], row);
    }

    std::vector<Label> finals;
    if (!matrix.empty()) {
        for (size_t i = 0; i < matrix.back().size(); ++i) {
            const auto &labels = matrix.back()[i];
            for (size_t r = 0; r < labels.size(); ++r)
                retain(finals, {labels[r].loss, labels[r].shape, i, r, nullptr, labels[r].roads});
        }
    }
    Json variants = Json::array();
    for (const auto &candidate : finals) {
        if (candidate.loss > finals.front().loss + 3.5)
            break;
        variants.push_back(assemble(g, obs, matrix, candidate));
    }
    auto result = variants.empty() ? assemble(g, obs, matrix, {}) : variants.front();
    result["traffic_model"] = "synthetic";
    result["entity_id"] = entity;
    result["from"] = iso_time(from);
    result["to"] = iso_time(to);
    result["observations"] = obs.size();
    result["rejected"] = rejected;
    result["variants"] = std::move(variants);
    return result;
}
Json locate(const Dataset &d, const RoadGraph &g, uint64_t entity, int64_t at) {
    auto it = d.by_entity.find(entity);
    if (it == d.by_entity.end())
        return {{"zones", Json::array()}, {"message", "Нет наблюдений субъекта"}};
    const Observation *last = nullptr;
    std::map<uint64_t, double> habit;
    for (auto idx : it->second) {
        const auto &o = d.observations[idx];
        if (o.ts_ms > at)
            break;
        last = &o;
        int h = ((o.ts_ms + 10800000) / 3600000) % 24;
        int target = ((at + 10800000) / 3600000) % 24;
        if (!o.edge_candidates.empty() && std::abs(h - target) <= 1)
            habit[o.edge_candidates.front()] += o.confidence;
    }
    if (!last)
        return {{"zones", Json::array()}, {"message", "Нет наблюдений до выбранного момента"}};
    double elapsed = std::max(0.0, (at - last->ts_ms) / 1000.0);
    auto edges =
        g.reachable(g.nearest_node({last->lat, last->lon}), std::min(elapsed, 7200.0) + 60);
    if (edges.empty())
        edges = last->edge_candidates;
    std::map<uint64_t, std::pair<double, Point>> cells;
    for (auto id : edges) {
        Point p = g.nodes[g.edges[id].dst].point;
        auto cell = h3_cell(p, 8);
        double w = std::exp(-meters(p, {last->lat, last->lon}) / std::max(100.0, elapsed * 8)) +
                   habit[id] * 0.3;
        cells[cell].first += w;
        cells[cell].second = p;
    }
    std::vector<std::pair<uint64_t, std::pair<double, Point>>> rank(cells.begin(), cells.end());
    std::sort(rank.begin(), rank.end(),
              [](const auto &a, const auto &b) { return a.second.first > b.second.first; });
    double sum = 0;
    for (const auto &item : rank)
        sum += item.second.first;
    Json zones = Json::array();
    for (size_t i = 0; i < std::min<size_t>(3, rank.size()); ++i) {
        const auto &[id, value] = rank[i];
        zones.push_back({{"h3", std::to_string(id)},
                         {"lat", value.second.lat},
                         {"lon", value.second.lon},
                         {"probability", sum > 0 ? value.first / sum : 0},
                         {"radius_m", 700}});
    }
    return {{"entity_id", entity},
            {"at", iso_time(at)},
            {"last_observation", iso_time(last->ts_ms)},
            {"stale", elapsed > 7200},
            {"zones", zones},
            {"method", "Изохрона и регулярные места по наблюдениям"}};
}
Json traversal(const Dataset &d, const RoadGraph &g, uint64_t entity, int64_t from, int64_t to) {
    auto route = reconstruct(d, g, entity, from, to);
    Json edges = Json::array();
    for (auto id : route.value("edge_ids", std::vector<uint64_t>{}))
        edges.push_back({{"edge_id", id}, {"probability", route["confidence"]}});
    return {{"edges", edges}};
}
} // namespace trassa
