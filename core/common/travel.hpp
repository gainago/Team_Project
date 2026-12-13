#pragma once
#include "types.hpp"
namespace trassa {
// Synthetic speeds in km/h. Each road edge uses its own entry time in Moscow.
inline double speed_kmh(TravelMode mode, double edge_speed, int64_t at_ms) {
    if (mode == TravelMode::Walk)
        return 5.4;
    if (mode == TravelMode::Metro)
        return 42.;
    const auto hour = ((at_ms % 86400000 + 10800000 + 86400000) % 86400000) / 3600000;
    const bool peak = (hour >= 7 && hour < 10) || (hour >= 17 && hour < 20);
    const double limit = std::max(5., edge_speed);
    const double free_speed = mode == TravelMode::Bus ? std::min(35., limit * .8) : limit;
    return free_speed * (peak ? .60 : .92);
}
inline double travel_seconds(TravelMode mode, double speed, double distance, int64_t at_ms) {
    return distance * 3.6 / speed_kmh(mode, speed, at_ms);
}
} // namespace trassa
