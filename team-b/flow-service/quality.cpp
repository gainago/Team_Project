#include "flow.hpp"
#include "route.hpp"
#include <numeric>

namespace trassa {
Json score_quality(const Json &facts) {
    auto ratio = [](double n, double d) { return d > 0 ? Json(n / d) : Json(nullptr); };
    auto errors = facts.at("position_errors_m").get<std::vector<double>>();
    const size_t n = errors.size();
    const double position_sum = std::accumulate(errors.begin(), errors.end(), 0.);
    std::sort(errors.begin(), errors.end());
    const Json median = n ? Json((errors[(n - 1) / 2] + errors[n / 2]) / 2) : Json(nullptr);
    size_t valid = 0, covered = 0;
    double mape = 0;
    Json scores = Json::array();
    for (const auto &w : facts.at("windows")) {
        const double truth = w.at("truth");
        const auto &ci = w.at("ci90");
        const bool hit = ci.at(0).get<double>() <= truth && truth <= ci.at(1).get<double>();
        Json error = nullptr;
        if (truth > 0) {
            double relative = std::abs(w.at("estimate").get<double>() - truth) / truth;
            error = relative;
            mape += relative;
            ++valid;
            covered += hit;
        }
        scores.push_back({{"error", error}, {"covered", hit}});
    }
    return {{"metrics",
             {{"route_edge_recall", ratio(facts.at("matched_m"), facts.at("total_m"))},
              {"position_mean_m", ratio(position_sum, n)},
              {"position_median_m", median},
              {"identity_precision", ratio(facts.at("correct"), facts.at("linked"))},
              {"flow_mape", ratio(mape, valid)},
              {"ci90_coverage", ratio(covered, valid)}}},
            {"scores", std::move(scores)},
            {"flow_samples", valid}};
}
Json evaluate(const Dataset &d, const RoadGraph &g, const Analytics &analytics) {
    constexpr int64_t hour_ms = 3600000, day_ms = 24 * hour_ms;
    const int64_t test_start = d.config.days >= 5 ? d.start + 4 * day_ms : d.start;
    struct FlowWindow {
        int hour;
        int64_t from, to;
        std::unordered_set<uint64_t> agents;
    };
    Json samples = Json::array(), unavailable_areas = Json::array();
    Json comparisons = Json::array();
    for (const auto *area : {"m4", "kashira", "vidnoe"}) {
        std::vector<uint64_t> edges;
        try {
            edges = g.resolve({{"area", area}});
        } catch (const std::invalid_argument &e) {
            unavailable_areas.push_back({{"area", area}, {"reason", e.what()}});
            continue;
        }
        std::vector<FlowWindow> windows;
        for (int64_t day = test_start; day < d.end; day += day_ms)
            for (int hour : {8, 13, 18}) {
                const int64_t from = day + hour * hour_ms;
                if (from < d.end)
                    windows.push_back({hour, from, std::min(from + hour_ms, d.end), {}});
            }
        const std::unordered_set<uint64_t> edge_set(edges.begin(), edges.end());
        for (const auto &trace : d.truth) {
            if (!edge_set.contains(trace.edge))
                continue;
            for (auto &window : windows)
                if (trace.enter < window.to && trace.exit > window.from)
                    window.agents.insert(trace.agent);
        }
        for (const auto &window : windows) {
            const auto from = iso_time(window.from), to = iso_time(window.to);
            const auto result =
                count_flow(d, g, {{"segment", {{"edge_ids", edges}}}, {"from", from}, {"to", to}},
                           false, analytics);
            const size_t truth = window.agents.size();
            const auto &ci90 = result["ci90"];
            comparisons.push_back(
                {{"truth", truth}, {"estimate", result["people"]}, {"ci90", ci90}});
            samples.push_back({{"area", area},
                               {"hour", window.hour},
                               {"from", from},
                               {"to", to},
                               {"truth", truth},
                               {"estimate", result["people"]},
                               {"ci90", ci90}});
        }
    }

    std::unordered_map<uint64_t, std::vector<const Trace *>> truth_by_agent;
    for (const auto &trace : d.truth)
        if (d.by_entity.contains(trace.agent))
            truth_by_agent[trace.agent].push_back(&trace);

    double common_len = 0, true_len = 0;
    size_t route_n = 0;
    std::vector<double> position_errors;
    for (int64_t day = test_start; day < d.end; day += day_ms) {
        const int64_t day_end = std::min(day + day_ms, d.end), at = day + 9 * hour_ms;
        size_t daily_routes = 0;
        for (const auto &agent : d.agents) {
            if (daily_routes == 24)
                break;
            const auto it = truth_by_agent.find(agent.entity);
            if (it == truth_by_agent.end())
                continue;
            std::unordered_set<uint64_t> truth;
            const Trace *nearest = nullptr;
            for (const auto *trace : it->second) {
                if (trace->edge != no_road && trace->enter < day_end && trace->exit > day)
                    truth.insert(trace->edge);
                if (trace->enter <= at && (!nearest || trace->enter > nearest->enter))
                    nearest = trace;
            }
            if (truth.empty())
                continue;
            const auto route = reconstruct(d, g, agent.entity, day, day_end);
            const auto route_edges = route.value("edge_ids", std::vector<uint64_t>{});
            const std::unordered_set<uint64_t> found(route_edges.begin(), route_edges.end());
            for (auto edge : truth) {
                true_len += g.edges[edge].length;
                if (found.contains(edge))
                    common_len += g.edges[edge].length;
            }
            ++daily_routes;
            if (nearest && at < day_end) {
                const auto loc = locate(d, g, agent.entity, at);
                if (!loc["zones"].empty()) {
                    const Point guess{loc["zones"][0]["lat"], loc["zones"][0]["lon"]};
                    const auto observed = nearest->edge == no_road
                                              ? g.metro.stations.at(nearest->to_node).point
                                              : g.nodes[g.edges[nearest->edge].dst].point;
                    const double error = meters(guess, observed);
                    position_errors.push_back(error);
                }
            }
        }
        route_n += daily_routes;
    }
    size_t linked = 0, correct_links = 0;
    for (const auto &o : d.observations) {
        if (o.ts_ms < test_start || o.ts_ms >= d.end || o.entity_id >= 2000000000ULL)
            continue;
        ++linked;
        auto expected = d.truth_identity.find(o.ext_id);
        if (expected != d.truth_identity.end() && expected->second == o.entity_id)
            ++correct_links;
    }
    // Only numeric comparisons cross this boundary. Retain dates, areas and identities here.
    const auto score = analytics.quality({{"matched_m", common_len},
                                          {"total_m", true_len},
                                          {"linked", linked},
                                          {"correct", correct_links},
                                          {"position_errors_m", std::move(position_errors)},
                                          {"windows", std::move(comparisons)}});
    const auto &scores = score.at("scores");
    for (size_t i = 0; i < samples.size(); ++i) {
        samples[i]["error"] = scores.at(i).at("error");
        samples[i]["covered"] = scores.at(i).at("covered");
    }
    const std::string split = d.config.days < 5 ? "Разведочная оценка: менее 5 суток"
                              : d.config.days == 5
                                  ? "Тестовые сутки 5"
                                  : "Тестовые сутки 5–" + std::to_string(d.config.days);
    return {{"split", split},
            {"test_from", iso_time(test_start)},
            {"test_to", iso_time(d.end)},
            {"fingerprint", d.fingerprint},
            {"samples", samples},
            {"unavailable_areas", unavailable_areas},
            {"metrics", score.at("metrics")},
            {"route_samples", route_n},
            {"flow_samples", score.at("flow_samples")},
            {"observations", d.observations.size()},
            {"rejected", d.rejected.size()},
            {"disclaimer", "Метрики вычислены по текущему прогону. Нагрузочные НФ-10…НФ-16 и "
                           "отказоустойчивость требуют отдельного стенда."}};
}
} // namespace trassa
