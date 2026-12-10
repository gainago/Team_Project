#pragma once
#include "gis/graph.hpp"
namespace trassa {
Json reconstruct(const Dataset &d, const RoadGraph &g, uint64_t entity, int64_t from, int64_t to);
Json locate(const Dataset &d, const RoadGraph &g, uint64_t entity, int64_t at);
Json traversal(const Dataset &d, const RoadGraph &g, uint64_t entity, int64_t from, int64_t to);
} // namespace trassa
