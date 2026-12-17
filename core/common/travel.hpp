#pragma once
#include "types.hpp"
namespace trassa {
inline constexpr char traffic_model[] = "base_speed";

inline double speed_kmh(TravelMode mode, double edge_speed) {
    if (mode == TravelMode::Walk)
        return 5.4;
    if (mode == TravelMode::Metro)
        return 42.;
    const double base = edge_speed > 0 ? edge_speed : 5.;
    return mode == TravelMode::Bus ? std::min(35., base * .8) : base;
}
inline double travel_seconds(TravelMode mode, double speed, double distance) {
    return distance * 3.6 / speed_kmh(mode, speed);
}
} // namespace trassa
