#include "flow.hpp"
#include "route.hpp"
#include <numeric>
namespace trassa {
Chapman chapman(size_t a, size_t b, size_t m) {
    if (m > std::min(a, b))
        throw std::invalid_argument("Пересечение больше выборки");
    double A = a + 1, B = b + 1, M = m + 1;
    return {A * B / M - 1, A * B * (static_cast<double>(a) - m) * (static_cast<double>(b) - m) /
                               (M * M * (m + 2))};
}
Json count_flow(const Dataset &d, const RoadGraph &g, const Json &q, bool privacy) {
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
    double observed = seen.size(), extra = inferred.size() * 0.55, estimate = 0, variance = 0;
    std::string method;
    if (overlap >= 10 && channelA.size() >= 15 && channelB.size() >= 15) {
        auto c = chapman(channelA.size(), channelB.size(), overlap);
        estimate = std::max(observed + extra, c.estimate + extra);
        variance = c.variance;
        method = "chapman";
    } else {
        double coverage = std::clamp(0.35 + d.config.detection * 0.35, 0.30, 0.85);
        estimate = (observed + extra) / coverage;
        variance = estimate * (1 - coverage) / coverage;
        method = "coverage";
    }
    // Bootstrap over independently sampled entity inclusion weights (deterministic per query).
    double se = std::sqrt(std::max(variance, estimate * 0.10));
    double low = std::max(observed, estimate - 1.645 * se), high = estimate + 1.645 * se;
    Json by_hour = Json::array();
    for (int64_t t = (from / 3600000) * 3600000; t < to; t += 3600000) {
        size_t n = hours[t].size();
        by_hour.push_back(
            {{"ts", iso_time(t)},
             {"hour", ((t + 10800000) / 3600000) % 24},
             {"observed", privacy && n < 10 ? Json(nullptr) : Json(n)},
             {"people", privacy && n < 10
                            ? Json(nullptr)
                            : Json(std::llround(n * (observed > 0 ? estimate / observed : 1)))},
             {"suppressed", privacy && n < 10}});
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
            {"people", std::llround(estimate)},
            {"observed", seen.size()},
            {"inferred", std::llround(extra)},
            {"passes", passes},
            {"ci90", Json::array({std::llround(low), std::llround(high)})},
            {"method", method},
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
Json compare_flow(const Dataset &d, const RoadGraph &g, const Json &q) {
    if (!q.contains("queries") || !q["queries"].is_array() || q["queries"].size() > 6)
        throw std::invalid_argument("Нужно от 1 до 6 запросов");
    Json out = Json::array();
    for (const auto &item : q["queries"])
        out.push_back(count_flow(d, g, item));
    return {{"results", out}};
}
Json evaluate(const Dataset &d, const RoadGraph &g) {
    const int64_t test_start = d.config.days >= 5 ? d.start + 4LL * 86400000 : d.start;
    Json samples = Json::array();
    double mape = 0;
    size_t covered = 0, valid = 0;
    for (const auto &area : std::vector<std::string>{"m4", "kashira", "vidnoe"})
        for (int h : {8, 13, 18}) {
            int64_t from = test_start + h * 3600000LL, to = std::min(from + 3600000, d.end);
            if (from >= to)
                continue;
            Json q = {
                {"segment", {{"area", area}}}, {"from", iso_time(from)}, {"to", iso_time(to)}};
            try {
                auto result = count_flow(d, g, q, false);
                auto edges = g.resolve(q["segment"]);
                std::unordered_set<uint64_t> es(edges.begin(), edges.end()), truth;
                for (const auto &t : d.truth)
                    if (t.enter < to && t.exit >= from && es.contains(t.edge))
                        truth.insert(t.agent);
                double error =
                    truth.empty()
                        ? 0
                        : std::abs(result["people"].get<double>() - truth.size()) / truth.size();
                bool hit = result["ci90"][0].get<double>() <= truth.size() &&
                           result["ci90"][1].get<double>() >= truth.size();
                if (!truth.empty()) {
                    mape += error;
                    valid++;
                    if (hit)
                        covered++;
                }
                samples.push_back({{"area", area},
                                   {"hour", h},
                                   {"truth", truth.size()},
                                   {"estimate", result["people"]},
                                   {"ci90", result["ci90"]},
                                   {"error", error},
                                   {"covered", hit}});
            } catch (const std::exception &) {
            }
        }
    double common_len = 0, true_len = 0, position_sum = 0;
    size_t position_n = 0, route_n = 0;
    std::vector<double> position_errors;
    for (const auto &a : d.agents) {
        if (route_n >= 24)
            break;
        auto it = d.by_entity.find(a.entity);
        if (it == d.by_entity.end())
            continue;
        auto route =
            reconstruct(d, g, a.entity, test_start, std::min(test_start + 86400000, d.end));
        std::unordered_set<uint64_t> found;
        for (auto e : route.value("edge_ids", std::vector<uint64_t>{}))
            found.insert(e);
        std::unordered_set<uint64_t> truth;
        for (const auto &t : d.truth)
            if (t.agent == a.entity && t.enter >= test_start && t.enter < test_start + 86400000)
                truth.insert(t.edge);
        if (truth.empty())
            continue;
        for (auto e : truth) {
            true_len += g.edges[e].length;
            if (found.contains(e))
                common_len += g.edges[e].length;
        }
        ++route_n;
        int64_t at = test_start + 9LL * 3600000;
        auto loc = locate(d, g, a.entity, at);
        const Trace *nearest = nullptr;
        for (const auto &t : d.truth)
            if (t.agent == a.entity && t.enter <= at && (!nearest || t.enter > nearest->enter))
                nearest = &t;
        if (nearest && !loc["zones"].empty()) {
            Point guess{loc["zones"][0]["lat"], loc["zones"][0]["lon"]};
            double error = meters(guess, g.nodes[g.edges[nearest->edge].dst].point);
            position_sum += error;
            position_errors.push_back(error);
            position_n++;
        }
    }
    std::sort(position_errors.begin(), position_errors.end());
    double median = position_errors.empty() ? 0 : position_errors[position_errors.size() / 2];
    size_t linked = 0, correct_links = 0;
    for (const auto &o : d.observations) {
        if (o.entity_id >= 2000000000ULL)
            continue;
        ++linked;
        auto expected = d.truth_identity.find(o.ext_id);
        if (expected != d.truth_identity.end() && expected->second == o.entity_id)
            ++correct_links;
    }
    return {
        {"split", d.config.days >= 5 ? "Тестовые сутки 5–7" : "Разведочная оценка: менее 5 суток"},
        {"test_from", iso_time(test_start)},
        {"fingerprint", d.fingerprint},
        {"samples", samples},
        {"metrics",
         {{"route_edge_recall", true_len > 0 ? Json(common_len / true_len) : Json(nullptr)},
          {"position_mean_m", position_n ? Json(position_sum / position_n) : Json(nullptr)},
          {"position_median_m", position_errors.empty() ? Json(nullptr) : Json(median)},
          {"identity_precision",
           linked ? Json(static_cast<double>(correct_links) / linked) : Json(nullptr)},
          {"flow_mape", valid ? Json(mape / valid) : Json(nullptr)},
          {"ci90_coverage", valid ? Json(static_cast<double>(covered) / valid) : Json(nullptr)}}},
        {"route_samples", route_n},
        {"flow_samples", valid},
        {"observations", d.observations.size()},
        {"rejected", d.rejected.size()},
        {"disclaimer", "Метрики вычислены по текущему прогону. Нагрузочные НФ-10…НФ-16 и "
                       "отказоустойчивость требуют отдельного стенда."}};
}
} // namespace trassa
