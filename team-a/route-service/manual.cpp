#include "common/travel.hpp"
#include "route.hpp"
#include <limits>
#include <regex>

namespace trassa {
namespace {
struct KnownPosition {
    Point point;
    int64_t time;
};
struct Leg {
    std::vector<uint64_t> middle;
    double distance_m{}, duration_s{};
    bool same_edge{};
};
struct Match {
    std::pair<double, double> cost = {std::numeric_limits<double>::infinity(), 0};
    size_t previous{};
    Leg leg;
};

std::vector<KnownPosition> read_positions(const Json &input) {
    if (!input.is_array() || input.size() < 2 || input.size() > 30)
        throw std::invalid_argument("Укажите от 2 до 30 опорных точек");
    static const std::regex timestamp(
        R"(^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(\.[0-9]{1,3})?(Z|[+-][0-9]{2}:[0-9]{2})$)");
    std::vector<KnownPosition> points;
    for (const auto &row : input) {
        Point p{row.at("lat").get<double>(), row.at("lon").get<double>()};
        if (!std::isfinite(p.lat) || !std::isfinite(p.lon) || std::abs(p.lat) > 90 ||
            std::abs(p.lon) > 180)
            throw std::invalid_argument("Некорректные широта или долгота");
        const auto time = row.at("at").get<std::string>();
        if (time.size() > 29 || !std::regex_match(time, timestamp))
            throw std::invalid_argument("Укажите дату и время ISO 8601 с часовым поясом");
        points.push_back({p, parse_time(time)});
    }
    std::sort(points.begin(), points.end(),
              [](const auto &a, const auto &b) { return a.time < b.time; });
    for (size_t i = 1; i < points.size(); ++i)
        if (points[i].time == points[i - 1].time)
            throw std::invalid_argument("У каждой опорной точки должно быть своё время");
    return points;
}

std::optional<Leg> connect(const RoadGraph &g, const EdgePosition &a, const EdgePosition &b,
                           int64_t at) {
    auto travel = [&](const Edge &edge, double length) {
        const auto seconds = travel_seconds(TravelMode::Car, edge.speed, length, at);
        at += std::llround(seconds * 1000);
        return seconds;
    };
    const auto &first = g.edges[a.edge], &last = g.edges[b.edge];
    if (a.edge == b.edge && a.offset_m <= b.offset_m) {
        const double length = b.offset_m - a.offset_m;
        return Leg{{}, length, travel(first, length), true};
    }
    auto middle = g.path(first.dst, last.src);
    if (middle.empty() && first.dst != last.src)
        return {};
    const double tail = first.length - a.offset_m;
    Leg out{std::move(middle), tail + b.offset_m, travel(first, tail)};
    for (auto id : out.middle) {
        const auto &edge = g.edges[id];
        out.distance_m += edge.length;
        out.duration_s += travel(edge, edge.length);
    }
    out.duration_s += travel(last, b.offset_m);
    return out;
}

Json leg_feature(const RoadGraph &g, const EdgePosition &a, const EdgePosition &b, const Leg &leg,
                 const KnownPosition &from, const KnownPosition &to) {
    Json geometry = Json::array();
    auto append = [&](Point p) {
        auto value = coordinate(p);
        if (geometry.empty() || geometry.back() != value)
            geometry.push_back(std::move(value));
    };
    const auto &first = g.edges[a.edge].geometry;
    append(a.point);
    std::vector<uint64_t> edges{a.edge};
    if (leg.same_edge) {
        for (size_t i = a.segment + 1; i <= b.segment; ++i)
            append(first[i]);
    } else {
        for (size_t i = a.segment + 1; i < first.size(); ++i)
            append(first[i]);
        for (auto id : leg.middle)
            for (auto p : g.edges[id].geometry)
                append(p);
        const auto &last = g.edges[b.edge].geometry;
        for (size_t i = 0; i <= b.segment; ++i)
            append(last[i]);
        edges.insert(edges.end(), leg.middle.begin(), leg.middle.end());
        edges.push_back(b.edge);
    }
    append(b.point);
    if (geometry.size() == 1)
        geometry.push_back(geometry.front());
    return {{"type", "Feature"},
            {"geometry", {{"type", "LineString"}, {"coordinates", std::move(geometry)}}},
            {"properties",
             {{"edge_ids", edges},
              {"distance_m", leg.distance_m},
              {"duration_s", leg.duration_s},
              {"from_ms", from.time},
              {"to_ms", to.time},
              {"inferred", true}}}};
}
} // namespace

Json reconstruct_manual(const RoadGraph &g, const Json &input) {
    const auto points = read_positions(input);
    std::vector<std::vector<EdgePosition>> positions(points.size());
    std::vector<std::vector<Match>> matches(points.size());
    for (size_t i = 0; i < points.size(); ++i) {
        const auto nearby = g.nearest_edges(points[i].point, 120, 6);
        if (nearby.empty())
            return {{"error", "В 120 м от точки " + std::to_string(i + 1) + " нет дороги"}};
        for (const auto &[id, distance] : nearby) {
            if (distance > nearby.front().second + 15)
                break;
            // Both directions of the same road can differ by rounding noise.
            const double snap_cost = std::round(distance * 100);
            positions[i].push_back(g.position_on_edge(points[i].point, id));
            auto &match = matches[i].emplace_back();
            if (i == 0) {
                match.cost = {snap_cost, 0};
                continue;
            }
            const double elapsed = (points[i].time - points[i - 1].time) / 1000.0;
            for (size_t j = 0; j < positions[i - 1].size(); ++j) {
                const auto &prior = matches[i - 1][j].cost;
                if (!std::isfinite(prior.first))
                    continue;
                auto leg = connect(g, positions[i - 1][j], positions[i].back(), points[i - 1].time);
                if (!leg || leg->duration_s > elapsed)
                    continue;
                auto cost = std::pair{prior.first + snap_cost, prior.second + leg->duration_s};
                if (cost < match.cost)
                    match = {cost, j, std::move(*leg)};
            }
        }
        if (std::none_of(matches[i].begin(), matches[i].end(),
                         [](const Match &m) { return std::isfinite(m.cost.first); }))
            return {{"error", "Между точками " + std::to_string(i) + " и " + std::to_string(i + 1) +
                                  " нет пути, достижимого за указанное время"}};
    }

    std::vector<size_t> chosen(points.size());
    chosen.back() =
        std::min_element(matches.back().begin(), matches.back().end(),
                         [](const Match &a, const Match &b) { return a.cost < b.cost; }) -
        matches.back().begin();
    for (size_t i = points.size() - 1; i > 0; --i)
        chosen[i - 1] = matches[i][chosen[i]].previous;
    Json anchors = Json::array(), features = Json::array();
    double distance = 0, duration = 0;
    for (size_t i = 0; i < points.size(); ++i) {
        const auto &p = points[i];
        const auto &snap = positions[i][chosen[i]];
        anchors.push_back({{"ts", iso_time(p.time)},
                           {"ts_ms", p.time},
                           {"lat", p.point.lat},
                           {"lon", p.point.lon},
                           {"snapped_lat", snap.point.lat},
                           {"snapped_lon", snap.point.lon},
                           {"snap_distance_m", meters(p.point, snap.point)}});
        if (i > 0) {
            const auto &leg = matches[i][chosen[i]].leg;
            features.push_back(
                leg_feature(g, positions[i - 1][chosen[i - 1]], snap, leg, points[i - 1], p));
            distance += leg.distance_m;
            duration += leg.duration_s;
        }
    }
    return {{"mode", "manual"},
            {"traffic_model", "synthetic"},
            {"geojson", feature_collection(std::move(features))},
            {"anchors", std::move(anchors)},
            {"distance_m", distance},
            {"duration_s", duration}};
}
} // namespace trassa
