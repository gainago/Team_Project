#include "flow.hpp"
namespace trassa {
Chapman chapman(size_t a, size_t b, size_t m) {
    if (m > std::min(a, b))
        throw std::invalid_argument("Пересечение больше выборки");
    double A = a + 1, B = b + 1, M = m + 1;
    return {A * B / M - 1, A * B * (static_cast<double>(a) - m) * (static_cast<double>(b) - m) /
                               (M * M * (m + 2))};
}
// Reference implementation for standalone builds and service failover.
Json estimate_flow(const Json &facts) {
    const auto a = facts.at("other").get<size_t>(), b = facts.at("cell").get<size_t>();
    const auto overlap = facts.at("overlap").get<size_t>();
    const double observed = facts.at("observed").get<double>();
    const double extra = facts.at("inferred").get<double>() * .55;
    const bool paired = overlap >= 10 && a >= 15 && b >= 15;
    double estimate, variance;
    if (paired) {
        const auto c = chapman(a, b, overlap);
        estimate = std::max(observed + extra, c.estimate + extra);
        variance = c.variance;
    } else {
        const double coverage =
            std::clamp(.35 + facts.at("detection").get<double>() * .35, .30, .85);
        estimate = (observed + extra) / coverage;
        variance = estimate * (1 - coverage) / coverage;
    }
    const double margin = 1.645 * std::sqrt(std::max(variance, estimate * .10));
    Json hourly = Json::array();
    for (const auto &n : facts.at("hours"))
        hourly.push_back(
            n.is_null()
                ? Json(nullptr)
                : Json(std::llround(n.get<double>() * (observed > 0 ? estimate / observed : 1))));
    return {{"people", std::llround(estimate)},
            {"inferred", std::llround(extra)},
            {"ci90", Json::array({std::llround(std::max(observed, estimate - margin)),
                                  std::llround(estimate + margin)})},
            {"method", paired ? "chapman" : "coverage"},
            {"hours", std::move(hourly)}};
}

Json count_flow(const Dataset &d, const RoadGraph &g, const Json &q, bool privacy,
                const Analytics &analytics) {
    auto started = std::chrono::steady_clock::now();
    auto edges = g.resolve(q.contains("segment") ? q["segment"] : q);
    std::unordered_set<uint64_t> edge_set(edges.begin(), edges.end());
    int64_t from = q.contains("from") ? parse_time(q["from"]) : d.start,
            to = q.contains("to") ? parse_time(q["to"]) : d.end;
    if (from >= to || to - from > 7LL * 86400000)
        throw std::invalid_argument("Интервал: от 1 секунды до 7 суток");
    std::unordered_set<uint64_t> seen, channelA, channelB;
    std::array<std::unordered_set<uint64_t>, 6> sources;
    std::map<int64_t, std::unordered_set<uint64_t>> hours;
    std::map<uint64_t, std::unordered_set<uint64_t>> heat;
    size_t passes = 0;
    // by_edge is a read index; use a set of indices so candidates do not duplicate observations.
    std::unordered_set<size_t> indices;
    for (auto edge : edges) {
        auto it = d.by_edge.find(edge);
        if (it != d.by_edge.end())
            indices.insert(it->second.begin(), it->second.end());
    }
    for (auto idx : indices) {
        const auto &o = d.observations[idx];
        if (o.ts_ms < from || o.ts_ms >= to)
            continue;
        seen.insert(o.entity_id);
        sources[o.source_id - 1].insert(o.entity_id);
        if (o.source_id == 5)
            channelB.insert(o.entity_id);
        else
            channelA.insert(o.entity_id);
        hours[(o.ts_ms / 3600000) * 3600000].insert(o.entity_id);
        for (auto e : o.edge_candidates)
            if (edge_set.contains(e))
                heat[e].insert(o.entity_id);
        ++passes;
    }
    if (privacy && seen.size() < 10)
        return {{"suppressed", true},
                {"k", 10},
                {"message",
                 "На участке меньше 10 наблюдённых субъектов. Увеличьте участок или интервал."},
                {"people", nullptr},
                {"ci90", nullptr},
                {"by_hour", Json::array()},
                {"by_source", Json::array()},
                {"heat", Json::array()}};
    // Complete a traversal only between bracketing observations within 30 minutes.
    double minlat = 90, maxlat = -90, minlon = 180, maxlon = -180;
    for (auto edge : edges) {
        auto p = g.nodes[g.edges[edge].src].point;
        minlat = std::min(minlat, p.lat);
        maxlat = std::max(maxlat, p.lat);
        minlon = std::min(minlon, p.lon);
        maxlon = std::max(maxlon, p.lon);
    }
    auto nearby = [&](const Observation &o) {
        return o.lat >= minlat - .02 && o.lat <= maxlat + .02 && o.lon >= minlon - .035 &&
               o.lon <= maxlon + .035;
    };
    std::unordered_set<uint64_t> inferred;
    for (const auto &[entity, items] : d.by_entity) {
        if (seen.contains(entity))
            continue;
        const Observation *previous = nullptr;
        for (auto idx : items) {
            const auto &o = d.observations[idx];
            if (o.ts_ms < from - 1800000)
                continue;
            if (o.ts_ms >= to + 1800000)
                break;
            if (previous && nearby(*previous) && nearby(o) && o.ts_ms - previous->ts_ms < 1800000 &&
                o.ts_ms >= from && previous->ts_ms < to && !previous->edge_candidates.empty() &&
                !o.edge_candidates.empty()) {
                auto path = g.path(g.edges[previous->edge_candidates.front()].dst,
                                   g.edges[o.edge_candidates.front()].src);
                if (g.path_length(path) < (o.ts_ms - previous->ts_ms) / 1000.0 * 45)
                    for (auto e : path)
                        if (edge_set.contains(e)) {
                            inferred.insert(entity);
                            break;
                        }
            }
            if (inferred.contains(entity))
                break;
            previous = &o;
        }
    }
    size_t overlap = 0;
    for (auto id : channelA)
        if (channelB.contains(id))
            ++overlap;
    // Keep individual ids and small groups on this side of the service boundary.
    Json counts = Json::array();
    const auto first_hour = (from / 3600000) * 3600000;
    for (int64_t t = first_hour; t < to; t += 3600000) {
        const auto n = hours[t].size();
        counts.push_back(privacy && n < 10 ? Json(nullptr) : Json(n));
    }
    const Json facts = {{"observed", seen.size()},     {"other", channelA.size()},
                        {"cell", channelB.size()},     {"overlap", overlap},
                        {"inferred", inferred.size()}, {"detection", d.config.detection},
                        {"hours", std::move(counts)}};
    const auto estimate = analytics.flow(facts);
    Json by_hour = Json::array();
    for (size_t i = 0; i < facts["hours"].size(); ++i) {
        const auto t = first_hour + static_cast<int64_t>(i) * 3600000;
        const auto &n = facts["hours"][i];
        by_hour.push_back({{"ts", iso_time(t)},
                           {"hour", ((t + 10800000) / 3600000) % 24},
                           {"observed", n},
                           {"people", n.is_null() ? Json(nullptr) : estimate.at("hours").at(i)},
                           {"suppressed", n.is_null()}});
    }
    Json by_source = Json::array();
    std::array<std::string, 6> names{"Камеры",   "АЗС",           "Аэропорт",
                                     "Магазины", "Сотовая связь", "Транспорт"};
    for (int i = 0; i < 6; ++i)
        by_source.push_back(
            {{"source_id", i + 1},
             {"name", names[i]},
             {"count",
              privacy && sources[i].size() < 10 ? Json(nullptr) : Json(sources[i].size())}});
    Json heat_json = Json::array();
    for (const auto &[edge, people] : heat)
        if (!privacy || people.size() >= 10)
            heat_json.push_back({{"edge_id", edge}, {"count", people.size()}});
    return {{"suppressed", false},
            {"people", estimate.at("people")},
            {"observed", seen.size()},
            {"inferred", estimate.at("inferred")},
            {"passes", passes},
            {"ci90", estimate.at("ci90")},
            {"method", estimate.at("method")},
            {"overlap", overlap},
            {"edge_count", edges.size()},
            {"by_hour", by_hour},
            {"by_source", by_source},
            {"heat", heat_json},
            {"from", iso_time(from)},
            {"to", iso_time(to)},
            {"elapsed_ms",
             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started)
                 .count()},
            {"note", "Уникальные синтетические субъекты; каналы могут быть зависимы. Оценка не "
                     "сертифицирована на реальном потоке."}};
}
Json compare_flow(const Dataset &d, const RoadGraph &g, const Json &q, const Analytics &analytics) {
    if (!q.contains("queries") || !q["queries"].is_array() || q["queries"].size() > 6)
        throw std::invalid_argument("Нужно от 1 до 6 запросов");
    Json out = Json::array();
    for (const auto &item : q["queries"])
        out.push_back(count_flow(d, g, item, true, analytics));
    return {{"results", out}};
}
} // namespace trassa
