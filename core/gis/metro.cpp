#include "metro.hpp"
#include "common/travel.hpp"
#include "graph.hpp"
#include <queue>

namespace trassa {
void MetroNetwork::load(const RoadGraph &roads, const Json &data) {
    stations.clear();
    lines_.clear();
    for (const auto &row : data.at("stations")) {
        const Point point{row.at("lat"), row.at("lon")};
        stations.push_back({row.at("name"), point, roads.nearest_node(point)});
    }
    using State = std::pair<uint32_t, size_t>; // station, arriving line
    std::vector<std::vector<State>> adjacent(stations.size());
    for (const auto &line : data.at("lines")) {
        const auto stops = line.at("stations").get<std::vector<uint32_t>>();
        for (size_t i = 1; i < stops.size(); ++i) {
            adjacent.at(stops[i - 1]).emplace_back(stops[i], lines_.size());
            adjacent.at(stops[i]).emplace_back(stops[i - 1], lines_.size());
        }
        lines_.push_back({line.at("name"), stops});
    }
    // A transfer depends on the arriving line. Precompute this small schematic network
    // once, keeping its station indices entirely separate from the road graph.
    paths_.assign(stations.size(), std::vector<MetroPath>(stations.size()));
    for (uint32_t origin = 0; origin < stations.size(); ++origin) {
        using Item = std::pair<double, State>;
        std::priority_queue<Item, std::vector<Item>, std::greater<Item>> queue;
        std::map<State, MetroPath> labels;
        const State start{origin, lines_.size()};
        labels[start].stations.push_back(origin);
        queue.emplace(0., start);
        while (!queue.empty()) {
            const auto [time, state] = queue.top();
            queue.pop();
            const auto &[at, line] = state;
            const auto &prior = labels.at(state);
            if (prior.duration_s != time)
                continue;
            auto &winner = paths_[origin][at];
            if (winner.stations.empty() || winner.duration_s > time)
                winner = prior;
            for (const auto &next : adjacent[at]) {
                const auto [to, via] = next;
                const bool transfer = state != start && line != via;
                const auto distance = meters(stations[at].point, stations[to].point);
                // Synthetic access/wait (90 s), station dwell (25 s) and interchange (4 min).
                const auto seconds =
                    travel_seconds(TravelMode::Metro, 0, distance, 0) + (state == start ? 90.
                                                                         : transfer     ? 240.
                                                                                        : 25.);
                auto &label = labels[next];
                if (!label.stations.empty() && label.duration_s <= time + seconds)
                    continue;
                label = prior;
                label.stations.push_back(to);
                label.lines.push_back(lines_[via].name);
                label.segment_s.push_back(seconds);
                label.distance_m += distance;
                label.duration_s += seconds;
                label.transfers += transfer;
                queue.emplace(label.duration_s, next);
            }
        }
    }
}

MetroPath MetroNetwork::path(uint32_t from, uint32_t to) const {
    if (from >= paths_.size() || to >= paths_.size())
        return {};
    return paths_[from][to];
}

Json MetroNetwork::geojson() const {
    Json features = Json::array();
    for (const auto &line : lines_) {
        Json coords = Json::array();
        for (auto index : line.stops)
            coords.push_back(coordinate(stations.at(index).point));
        features.push_back({{"type", "Feature"},
                            {"geometry", {{"type", "LineString"}, {"coordinates", coords}}},
                            {"properties", {{"name", line.name}, {"schematic", true}}}});
    }
    for (size_t i = 0; i < stations.size(); ++i) {
        const auto &s = stations[i];
        features.push_back({{"type", "Feature"},
                            {"geometry", {{"type", "Point"}, {"coordinates", coordinate(s.point)}}},
                            {"properties", {{"name", s.name}, {"station", i}}}});
    }
    return feature_collection(std::move(features));
}
} // namespace trassa
