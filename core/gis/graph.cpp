#include "graph.hpp"
#include "common/travel.hpp"
#include <boost/graph/dijkstra_shortest_paths.hpp>
#include <filesystem>
#include <queue>
namespace trassa {
void RoadGraph::load(const std::string &file) {
    std::ifstream f(file);
    if (!f)
        throw std::runtime_error("Не найден дорожный граф: " + file);
    Json j;
    f >> j;
    std::ifstream poi_file(std::filesystem::path(file).parent_path() / "places.json");
    if (poi_file)
        poi_file >> places;
    std::unordered_map<uint64_t, uint32_t> lookup;
    for (const auto &n : j.at("nodes")) {
        uint32_t id = nodes.size();
        lookup[n.at("node_id").get<uint64_t>()] = id;
        Point p{n.at("lat"), n.at("lon")};
        nodes.push_back({n.at("node_id"), p,
                         static_cast<uint16_t>((p.lat < 55.57 ? 2 : 0) + (p.lon > 37.72 ? 1 : 0))});
    }
    graph = BGraph(nodes.size());
    auto add = [&](const Json &e, bool reverse) {
        Edge edge;
        edge.id = edges.size();
        edge.src = lookup.at(e.at(reverse ? "dst" : "src").get<uint64_t>());
        edge.dst = lookup.at(e.at(reverse ? "src" : "dst").get<uint64_t>());
        edge.speed = e.value("maxspeed_kmh", 50.0);
        edge.name = e.value("name", std::string("Местная дорога"));
        edge.road_class = e.value("road_class", std::string("residential"));
        edge.bidirectional = !e.value("oneway", false);
        edge.reversed = reverse;
        if (e.contains("geometry")) {
            for (const auto &p : e["geometry"])
                edge.geometry.push_back({p[1], p[0]});
            if (reverse)
                std::reverse(edge.geometry.begin(), edge.geometry.end());
        } else
            edge.geometry = {nodes[edge.src].point, nodes[edge.dst].point};
        for (size_t k = 1; k < edge.geometry.size(); ++k)
            edge.length += meters(edge.geometry[k - 1], edge.geometry[k]);
        if (edge.length < 0.01)
            return;
        boost::add_edge(edge.src, edge.dst,
                        Weight{travel_seconds(TravelMode::Car, edge.speed, edge.length), edge.id},
                        graph);
        double minx = 180, miny = 90, maxx = -180, maxy = -90;
        for (auto p : edge.geometry) {
            minx = std::min(minx, p.lon);
            maxx = std::max(maxx, p.lon);
            miny = std::min(miny, p.lat);
            maxy = std::max(maxy, p.lat);
        }
        index_.insert({Box(GPoint(minx, miny), GPoint(maxx, maxy)), edge.id});
        edges.push_back(std::move(edge));
    };
    for (const auto &e : j.at("edges")) {
        const auto start = edges.size();
        add(e, false);
        if (edges.size() > start && edges.back().bidirectional)
            add(e, true);
    }
    if (nodes.empty() || edges.empty())
        throw std::runtime_error("Пустой граф");
    std::ifstream metro_file(std::filesystem::path(file).parent_path() / "metro.json");
    if (metro_file)
        metro.load(*this, Json::parse(metro_file));
}
uint32_t RoadGraph::nearest_node(Point p) const {
    double best = 1e30;
    uint32_t id = 0;
    for (uint32_t i = 0; i < nodes.size(); ++i) {
        double d = meters(p, nodes[i].point);
        if (d < best) {
            best = d;
            id = i;
        }
    }
    return id;
}
namespace {
struct Projection {
    size_t segment{};
    double fraction{}, distance_m{};
};
Projection project(Point p, const Edge &edge) {
    double best = 1e30;
    Projection projection;
    const double coslat = std::cos(p.lat * 3.141592653589793 / 180);
    for (size_t k = 1; k < edge.geometry.size(); ++k) {
        Point a = edge.geometry[k - 1], b = edge.geometry[k];
        double ax = (a.lon - p.lon) * coslat, ay = a.lat - p.lat, bx = (b.lon - p.lon) * coslat,
               by = b.lat - p.lat;
        double dx = bx - ax, dy = by - ay;
        double t = std::clamp(-(ax * dx + ay * dy) / (dx * dx + dy * dy + 1e-30), 0.0, 1.0);
        const double distance = std::hypot(ax + t * dx, ay + t * dy) * 111195.0;
        if (distance < best) {
            best = distance;
            projection = {k - 1, t, distance};
        }
    }
    return projection;
}
} // namespace
double RoadGraph::distance_to_edge(Point p, uint64_t id) const {
    return project(p, edges.at(id)).distance_m;
}
EdgePosition RoadGraph::position_on_edge(Point p, uint64_t id) const {
    const auto &edge = edges.at(id);
    const auto projection = project(p, edge);
    auto a = edge.geometry[projection.segment], b = edge.geometry[projection.segment + 1];
    double offset = meters(a, b) * projection.fraction;
    for (size_t i = 0; i < projection.segment; ++i)
        offset += meters(edge.geometry[i], edge.geometry[i + 1]);
    return {id,
            projection.segment,
            std::min(offset, edge.length),
            {std::lerp(a.lat, b.lat, projection.fraction),
             std::lerp(a.lon, b.lon, projection.fraction)}};
}
std::vector<std::pair<uint64_t, double>> RoadGraph::nearest_edges(Point p, double radius,
                                                                  size_t limit) const {
    double dy = radius / 111195.0,
           dx = dy / std::max(0.1, std::cos(p.lat * 3.141592653589793 / 180));
    std::vector<std::pair<Box, uint64_t>> found;
    index_.query(boost::geometry::index::intersects(
                     Box(GPoint(p.lon - dx, p.lat - dy), GPoint(p.lon + dx, p.lat + dy))),
                 std::back_inserter(found));
    std::vector<std::pair<uint64_t, double>> out;
    for (const auto &v : found) {
        double d = distance_to_edge(p, v.second);
        if (d <= radius)
            out.push_back({v.second, d});
    }
    std::sort(out.begin(), out.end(), [](auto a, auto b) {
        return a.second < b.second || (a.second == b.second && a.first < b.first);
    });
    if (out.size() > limit)
        out.resize(limit);
    return out;
}
std::vector<uint64_t> RoadGraph::path(uint32_t from, uint32_t to) const {
    if (from >= nodes.size() || to >= nodes.size())
        throw std::invalid_argument("Вершина вне графа");
    if (from == to)
        return {};
    uint64_t key = (uint64_t(from) << 32) | to;
    {
        std::lock_guard lock(cache_mutex_);
        if (auto it = cache_.find(key); it != cache_.end())
            return it->second;
    }
    std::shared_ptr<std::vector<uint32_t>> tree;
    {
        std::lock_guard lock(cache_mutex_);
        if (auto it = trees_.find(from); it != trees_.end())
            tree = it->second;
    }
    if (!tree) {
        tree = std::make_shared<std::vector<uint32_t>>(nodes.size());
        std::vector<double> dist(nodes.size());
        boost::dijkstra_shortest_paths(graph, from,
                                       boost::weight_map(boost::get(&Weight::seconds, graph))
                                           .distance_map(dist.data())
                                           .predecessor_map(tree->data()));
        std::lock_guard lock(cache_mutex_);
        if (trees_.size() > 4096)
            trees_.clear();
        trees_[from] = tree;
    }
    const auto &pred = *tree;
    std::vector<uint64_t> result;
    if (pred[to] != to) {
        uint32_t cur = to;
        for (size_t k = 0; cur != from && k < nodes.size(); ++k) {
            uint32_t prev = pred[cur];
            if (prev == cur) {
                result.clear();
                break;
            }
            auto [it, end] = boost::out_edges(prev, graph);
            uint64_t best = 0;
            double w = 1e30;
            for (; it != end; ++it)
                if (boost::target(*it, graph) == cur && graph[*it].seconds < w) {
                    best = graph[*it].edge;
                    w = graph[*it].seconds;
                }
            result.push_back(best);
            cur = prev;
        }
        std::reverse(result.begin(), result.end());
    }
    {
        std::lock_guard lock(cache_mutex_);
        if (cache_.size() > 40000)
            cache_.clear();
        cache_[key] = result;
    }
    return result;
}
std::vector<uint64_t> RoadGraph::alternative_path(uint32_t from, uint32_t to) const {
    const auto primary = path(from, to);
    if (primary.empty())
        return {};
    // Diversify with a soft cost on shared arcs. Bridges may be common to both paths.
    std::vector<bool> overlap(edges.size(), false);
    for (auto id : primary)
        overlap[id] = true;
    std::vector<double> costs(nodes.size(), std::numeric_limits<double>::infinity());
    std::vector<uint64_t> previous(nodes.size(), no_road);
    using Item = std::pair<double, uint32_t>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> queue;
    costs[from] = 0;
    queue.emplace(0, from);
    while (!queue.empty()) {
        const auto [cost, u] = queue.top();
        queue.pop();
        if (u == to)
            break;
        if (cost != costs[u])
            continue;
        auto [it, end] = boost::out_edges(u, graph);
        for (; it != end; ++it) {
            const auto &arc = graph[*it];
            const auto &edge = edges[arc.edge];
            const auto next = cost + arc.seconds * (overlap[edge.id] ? 2.5 : 1.);
            if (driveable(edge) && next < costs[edge.dst]) {
                previous[edge.dst] = edge.id;
                costs[edge.dst] = next;
                queue.emplace(next, edge.dst);
            }
        }
    }
    if (previous[to] == no_road)
        return {};
    std::vector<uint64_t> result;
    for (auto node = to; node != from; node = edges[previous[node]].src)
        result.push_back(previous[node]);
    std::reverse(result.begin(), result.end());
    if (result == primary)
        return {};
    return result;
}
std::vector<uint64_t> RoadGraph::reachable(uint32_t from, double seconds) const {
    std::vector<double> d(nodes.size());
    boost::dijkstra_shortest_paths(
        graph, from, boost::weight_map(boost::get(&Weight::seconds, graph)).distance_map(d.data()));
    std::vector<uint64_t> out;
    for (const auto &e : edges)
        if (d[e.src] + travel_seconds(TravelMode::Car, e.speed, e.length) <= seconds)
            out.push_back(e.id);
    return out;
}
double RoadGraph::path_length(const std::vector<uint64_t> &ids) const {
    double d = 0;
    for (auto i : ids)
        d += edges.at(i).length;
    return d;
}
Json RoadGraph::geojson(const std::vector<uint64_t> &ids, bool unique) const {
    Json f = Json::array();
    auto add = [&](const Edge &e) {
        if (unique && e.src > e.dst) {
            auto [it, end] = boost::out_edges(e.dst, graph);
            bool reverse = false;
            for (; it != end; ++it)
                if (boost::target(*it, graph) == e.src) {
                    reverse = true;
                    break;
                }
            if (reverse)
                return;
        }
        Json c = Json::array();
        for (auto p : e.geometry)
            c.push_back(coordinate(p));
        f.push_back({{"type", "Feature"},
                     {"geometry", {{"type", "LineString"}, {"coordinates", c}}},
                     {"properties",
                      {{"edge_id", e.id},
                       {"name", e.name},
                       {"length_m", e.length},
                       {"road_class", e.road_class},
                       {"partition", nodes[e.src].partition}}}});
    };
    if (ids.empty()) {
        for (const auto &e : edges)
            add(e);
    } else
        for (auto i : ids)
            if (i < edges.size())
                add(edges[i]);
    return feature_collection(f);
}
Json RoadGraph::route_json(const std::vector<uint64_t> &ids, int64_t at_ms) const {
    Json c = Json::array();
    double sec = 0;
    for (auto i : ids) {
        const auto &e = edges.at(i);
        for (auto p : e.geometry)
            c.push_back(coordinate(p));
        sec += travel_seconds(TravelMode::Car, e.speed, e.length);
    }
    return {{"type", "Feature"},
            {"geometry", {{"type", "LineString"}, {"coordinates", c}}},
            {"properties",
             {{"edge_ids", ids},
              {"distance_m", path_length(ids)},
              {"duration_s", sec},
              {"traffic_model", traffic_model},
              {"from_ms", at_ms}}}};
}
std::vector<uint64_t> RoadGraph::resolve(const Json &s) const {
    std::set<uint64_t> out;
    if (s.contains("edge_ids")) {
        for (const auto &i : s["edge_ids"]) {
            auto id = i.get<uint64_t>();
            if (id >= edges.size())
                throw std::invalid_argument("Неизвестное ребро");
            out.insert(id);
        }
    } else if (s.contains("area")) {
        std::string area = s["area"];
        for (const auto &e : edges) {
            Point p = nodes[e.src].point;
            bool accept =
                (area == "m4" &&
                 (e.road_class == "motorway" || e.name.find("Дон") != std::string::npos)) ||
                (area == "kashira" && e.name.find("Кашир") != std::string::npos) ||
                (area == "vidnoe" && meters(p, {55.553, 37.709}) < 4000) ||
                (area == "razvilka" && meters(p, {55.590, 37.744}) < 2700) ||
                (area == "airport" && meters(p, {55.451, 37.858}) < 7000) || area == "all";
            if (accept)
                out.insert(e.id);
        }
    } else if (s.contains("geometry")) {
        const auto &geo = s["geometry"];
        auto type = geo.value("type", std::string());
        if (type == "Polygon") {
            boost::geometry::model::polygon<GPoint> poly;
            for (const auto &p : geo.at("coordinates").at(0))
                boost::geometry::append(poly.outer(), GPoint(p[0], p[1]));
            boost::geometry::correct(poly);
            for (const auto &e : edges) {
                bool hit = false;
                for (auto p : e.geometry)
                    if (boost::geometry::covered_by(GPoint(p.lon, p.lat), poly)) {
                        hit = true;
                        break;
                    }
                if (hit)
                    out.insert(e.id);
            }
        } else if (type == "LineString") {
            std::optional<uint32_t> prev;
            for (const auto &p : geo.at("coordinates")) {
                uint32_t node = nearest_node({p[1], p[0]});
                if (prev) {
                    auto route = path(*prev, node);
                    out.insert(route.begin(), route.end());
                }
                prev = node;
            }
        } else
            throw std::invalid_argument("Поддерживаются Polygon и LineString");
    } else
        throw std::invalid_argument("Укажите area, edge_ids или geometry");
    if (out.empty())
        throw std::invalid_argument("На участке нет рёбер дорожного графа");
    return {out.begin(), out.end()};
}
} // namespace trassa
