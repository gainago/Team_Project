#pragma once
#include "gis/graph.hpp"
namespace trassa {
struct Chapman {
    double estimate{}, variance{};
};
Chapman chapman(size_t a, size_t b, size_t overlap);
Json count_flow(const Dataset &d, const RoadGraph &g, const Json &query, bool privacy = true);
Json compare_flow(const Dataset &d, const RoadGraph &g, const Json &query);
Json evaluate(const Dataset &d, const RoadGraph &g);
} // namespace trassa
