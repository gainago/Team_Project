#pragma once
#include "gis/graph.hpp"
#include <functional>
namespace trassa {
struct Chapman {
    double estimate{}, variance{};
};
Chapman chapman(size_t a, size_t b, size_t overlap);
Json estimate_flow(const Json &facts);
Json score_quality(const Json &facts);
struct Analytics {
    std::function<Json(const Json &)> flow = estimate_flow;
    std::function<Json(const Json &)> quality = score_quality;
};
Json count_flow(const Dataset &d, const RoadGraph &g, const Json &query, bool privacy = true,
                const Analytics &analytics = {});
Json compare_flow(const Dataset &d, const RoadGraph &g, const Json &query,
                  const Analytics &analytics = {});
Json evaluate(const Dataset &d, const RoadGraph &g, const Analytics &analytics = {});
} // namespace trassa
