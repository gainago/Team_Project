#include "route.hpp"
namespace trassa {
Json reconstruct(const Dataset &d, const RoadGraph &g, uint64_t entity, int64_t from, int64_t to) {
    auto it = d.by_entity.find(entity);
    if (it == d.by_entity.end())
        return {{"entity_id", entity},      {"geojson", feature_collection(Json::array())},
                {"anchors", Json::array()}, {"distance_m", 0},
                {"confidence", 0},          {"rejected", 0}};
    std::vector<const Observation *> obs;
    size_t rejected = 0;
    for (auto idx : it->second) {
        const auto &o = d.observations[idx];
        if (o.ts_ms < from || o.ts_ms >= to)
            continue;
        if (o.edge_candidates.empty())
            continue;
        if (o.geom_kind == GeomKind::Zone && !obs.empty() && o.ts_ms - obs.back()->ts_ms < 60000)
            continue;
        if (!obs.empty()) {
            const auto &prev = *obs.back();
            double elapsed = (o.ts_ms - prev.ts_ms) / 1000.0;
            double min_dist = std::max(0.0, meters({o.lat, o.lon}, {prev.lat, prev.lon}) -
                                                o.accuracy_m - prev.accuracy_m);
            if (elapsed <= 0 || min_dist / elapsed > 55.0) {
                ++rejected;
                continue;
            }
        }
        obs.push_back(&o);
        if (obs.size() >= 1800)
            break;
    }
    Json features = Json::array(), anchors = Json::array();
    double total = 0, weighted = 0;
    std::vector<uint64_t> all_edges;
    for (auto *o : obs)
        anchors.push_back({{"ts", iso_time(o->ts_ms)},
                           {"ts_ms", o->ts_ms},
                           {"lat", o->lat},
                           {"lon", o->lon},
                           {"source_id", o->source_id},
                           {"device_id", o->device_id},
                           {"accuracy_m", o->accuracy_m},
                           {"confidence", o->confidence}});
    size_t begin = 0;
    while (begin < obs.size()) {
        size_t end = begin + 1;
        while (end < obs.size() && obs[end]->ts_ms - obs[end - 1]->ts_ms <= 7200000)
            ++end;
        std::vector<std::vector<double>> score(end - begin);
        std::vector<std::vector<size_t>> back(end - begin);
        for (size_t i = begin; i < end; ++i) {
            const auto &o = *obs[i];
            size_t row = i - begin;
            score[row].assign(o.edge_candidates.size(), -1e100);
            back[row].assign(o.edge_candidates.size(), 0);
            for (size_t k = 0; k < o.edge_candidates.size(); ++k) {
                auto eid = o.edge_candidates[k];
                double dist = g.distance_to_edge({o.lat, o.lon}, eid);
                double sigma = std::max(12.0, static_cast<double>(o.accuracy_m));
                double emission = o.geom_kind == GeomKind::Zone
                                      ? -std::log(static_cast<double>(o.edge_candidates.size()))
                                      : -0.5 * dist * dist / (sigma * sigma);
                if (row == 0) {
                    score[row][k] = emission;
                    continue;
                }
                const auto &prev = *obs[i - 1];
                double elapsed = (o.ts_ms - prev.ts_ms) / 1000.0;
                double direct = meters({o.lat, o.lon}, {prev.lat, prev.lon});
                for (size_t pk = 0; pk < prev.edge_candidates.size(); ++pk) {
                    auto peid = prev.edge_candidates[pk];
                    auto path = g.path(g.edges[peid].dst, g.edges[eid].src);
                    bool connected =
                        g.edges[peid].dst == g.edges[eid].src || !path.empty() || peid == eid;
                    if (!connected)
                        continue;
                    double length = peid == eid
                                        ? direct
                                        : g.path_length(path) +
                                              (g.edges[peid].length + g.edges[eid].length) / 2;
                    if (length > elapsed * 55 + prev.accuracy_m + o.accuracy_m)
                        continue;
                    double beta =
                        std::max(80.0, static_cast<double>(prev.accuracy_m + o.accuracy_m));
                    double candidate =
                        score[row - 1][pk] - std::abs(length - direct) / beta + emission;
                    if (candidate > score[row][k]) {
                        score[row][k] = candidate;
                        back[row][k] = pk;
                    }
                }
            }
        }
        std::vector<size_t> states(end - begin);
        states.back() =
            std::max_element(score.back().begin(), score.back().end()) - score.back().begin();
        for (size_t row = states.size() - 1; row > 0; --row)
            states[row - 1] = back[row][states[row]];
        for (size_t i = begin; i < end; ++i) {
            uint64_t eid = obs[i]->edge_candidates[states[i - begin]];
            std::vector<uint64_t> ids{eid};
            double confidence = obs[i]->geom_kind == GeomKind::Zone ? 0.45 : 0.88;
            if (i > begin) {
                uint64_t prev = obs[i - 1]->edge_candidates[states[i - begin - 1]];
                auto path = g.path(g.edges[prev].dst, g.edges[eid].src);
                double gap = (obs[i]->ts_ms - obs[i - 1]->ts_ms) / 1000.0;
                double length = g.path_length(path);
                if (length <= gap * 55 &&
                    (!path.empty() || g.edges[prev].dst == g.edges[eid].src)) {
                    ids = std::move(path);
                    ids.push_back(eid);
                } else if (prev != eid)
                    confidence = 0.20;
                confidence *= std::exp(-gap / 9000.0);
            }
            auto feature = g.route_json(ids);
            feature["properties"]["confidence"] = std::clamp(confidence, 0.0, 1.0);
            feature["properties"]["ts"] = iso_time(obs[i]->ts_ms);
            feature["properties"]["inferred"] = ids.size() > 1;
            features.push_back(std::move(feature));
            double length = g.path_length(ids);
            total += length;
            weighted += length * confidence;
            all_edges.insert(all_edges.end(), ids.begin(), ids.end());
        }
        begin = end;
    }
    std::sort(all_edges.begin(), all_edges.end());
    all_edges.erase(std::unique(all_edges.begin(), all_edges.end()), all_edges.end());
    return {{"entity_id", entity},    {"geojson", feature_collection(features)},
            {"anchors", anchors},     {"edge_ids", all_edges},
            {"distance_m", total},    {"confidence", total > 0 ? weighted / total : 0},
            {"rejected", rejected},   {"observations", obs.size()},
            {"from", iso_time(from)}, {"to", iso_time(to)}};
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
        if (std::abs(h - target) <= 1)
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
