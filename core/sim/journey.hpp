#pragma once
#include "gis/graph.hpp"

namespace trassa {

// Only driving a personal car updates parked. A failed itinerary never changes the
// traveller's state, even if its first leg was feasible.
struct Traveller {
    uint32_t node{};
    int64_t available{};
    std::optional<uint32_t> parked;
};
struct Journey {
    Traveller end;
    std::vector<Trace> steps;
    uint32_t boardings{}, legs{};
    double distance_m{};
};
class JourneyPlanner {
  public:
    JourneyPlanner(const RoadGraph &g, const std::vector<Observer> &observers,
                   uint32_t max_transfers, std::mt19937_64 &rng);
    std::optional<Journey> plan(Traveller start, uint32_t to, bool refuel);
    size_t bus_observer(uint32_t node) const {
        return stops_.at(node);
    }

  private:
    const RoadGraph &g_;
    std::map<uint32_t, size_t> stops_;
    std::unordered_map<uint32_t, uint32_t> nearest_stops_;
    uint32_t max_boardings_;
    std::mt19937_64 &rng_;

    double distance(uint32_t from, uint32_t to) const;
    bool road(Journey &j, uint32_t to, TravelMode mode, double limit_m = 1e9);
    bool drive(Journey &j, uint32_t to, bool park_nearby);
    uint32_t nearest_stop(uint32_t node);
    bool bus(Journey &j, uint32_t to, bool finish);
    bool connect(Journey &j, uint32_t to, uint32_t rides);
    bool metro(Journey &j, uint32_t to, uint32_t rides);
};
} // namespace trassa
