#include "journey.hpp"
#include "common/travel.hpp"

namespace trassa {
namespace {
using Mode = TravelMode;

// Synthetic service window in Moscow time. No real schedules are imported.
bool service_open(int64_t ms) {
    const auto minutes = (ms / 60000 + 180) % 1440;
    return minutes >= 330 || minutes < 30;
}
} // namespace

JourneyPlanner::JourneyPlanner(const RoadGraph &g, const std::vector<Observer> &observers,
                               uint32_t max_transfers, std::mt19937_64 &rng)
    : g_(g), max_boardings_(max_transfers + 1), rng_(rng) {
    for (size_t i = 0; i < observers.size(); ++i) {
        const auto &s = observers[i];
        if (s.type != "transit" || s.station >= 0)
            continue;
        const auto node = g.nearest_node(s.point);
        if (meters(g.nodes[node].point, s.point) <= s.radius_m)
            stops_.emplace(node, i);
    }
}

double JourneyPlanner::distance(uint32_t from, uint32_t to) const {
    return meters(g_.nodes[from].point, g_.nodes[to].point);
}

bool JourneyPlanner::road(Journey &j, uint32_t to, Mode mode, double limit_m) {
    if (j.end.node == to)
        return mode == Mode::Walk;
    if (mode == Mode::Car && j.end.parked != j.end.node)
        return false;
    if (mode == Mode::Bus && (!stops_.contains(j.end.node) || !stops_.contains(to)))
        return false;
    auto path = g_.path(j.end.node, to);
    const auto length = g_.path_length(path);
    if (path.empty() || length > limit_m || (mode == Mode::Bus && length < 450))
        return false;
    auto &time = j.end.available;
    if (mode != Mode::Walk)
        ++j.boardings;
    if (mode == Mode::Taxi || mode == Mode::Bus)
        time += (2 + rng_() % 6) * 60000;
    if (mode == Mode::Bus && !service_open(time))
        return false;
    for (auto id : path) {
        const auto &edge = g_.edges[id];
        if (mode == Mode::Walk ? !walkable(edge) : !driveable(edge))
            return false;
        const int64_t duration =
            std::max(1LL, std::llround(1000 * travel_seconds(mode, edge.speed, edge.length)));
        j.steps.push_back({0, id, time, time + duration, mode, 0, j.legs, edge.src, edge.dst});
        time += duration;
        j.distance_m += edge.length;
    }
    ++j.legs;
    j.end.node = to;
    if (mode == Mode::Car)
        j.end.parked = to;
    return true;
}

bool JourneyPlanner::drive(Journey &j, uint32_t to, bool park_nearby) {
    if (!j.end.parked || distance(j.end.node, *j.end.parked) > 900 ||
        !road(j, *j.end.parked, Mode::Walk, 900))
        return false;
    if (park_nearby && rng_() % 4 == 0) {
        auto path = g_.path(j.end.node, to);
        if (path.size() > 1) {
            const auto &last = g_.edges[path.back()];
            if (last.length <= 400 && walkable(last))
                return road(j, last.src, Mode::Car) && road(j, to, Mode::Walk, 400);
        }
    }
    return road(j, to, Mode::Car);
}

uint32_t JourneyPlanner::nearest_stop(uint32_t node) {
    if (auto i = nearest_stops_.find(node); i != nearest_stops_.end())
        return i->second;
    auto best = stops_.begin()->first;
    double closest = distance(node, best);
    for (auto [candidate, observer] : stops_) {
        const double d = distance(node, candidate);
        if (d < closest) {
            best = candidate;
            closest = d;
        }
    }
    nearest_stops_.emplace(node, best);
    return best;
}

bool JourneyPlanner::bus(Journey &j, uint32_t to, bool finish) {
    if (stops_.size() < 2)
        return false;
    const auto first = nearest_stop(j.end.node), last = nearest_stop(to);
    if (first == last || distance(j.end.node, first) > 1000 || distance(last, to) > 1000)
        return false;
    // At a transfer, start the next leg at the alighting stop. Walking to an
    // intermediate guide point and back to the same stop would add a false loop.
    return road(j, first, Mode::Walk, 1250) && road(j, last, Mode::Bus) &&
           (!finish || road(j, to, Mode::Walk, 1250));
}

// A surface connection may be a whole trip or either side of a metro ride.
// Only actual boardings consume the requested count. Walks do not.
bool JourneyPlanner::connect(Journey &j, uint32_t to, uint32_t rides) {
    if (!rides)
        return distance(j.end.node, to) <= 1200 && road(j, to, Mode::Walk, 1400);
    const auto path = g_.path(j.end.node, to);
    if (path.size() < rides)
        return false;
    const double span = g_.path_length(path) / rides;
    if (rides > 1 && span < 450)
        return false;

    // Pick transfer nodes in order along the road corridor. Prefer a nearby
    // bus stop or the traveller's parked car over an arbitrary roadside pickup.
    size_t cursor = 0;
    double travelled = 0;
    Mode previous = Mode::Walk;
    for (uint32_t i = 1; i <= rides; ++i) {
        const bool finish = i == rides;
        uint32_t target = to;
        if (!finish) {
            while (cursor + 1 < path.size() &&
                   travelled + g_.edges[path[cursor]].length / 2 < span * i) {
                travelled += g_.edges[path[cursor++]].length;
            }
            if (!cursor)
                return false;
            target = g_.edges[path[cursor - 1]].dst;
            const double radius = std::min(500., span * .4);
            // Adjacent guide points may share the same nearest stop. Do not
            // spend a boarding at the current position or finish prematurely.
            auto usable = [&](uint32_t node) {
                return node != j.end.node && node != to && distance(target, node) <= radius;
            };
            if (j.end.parked && usable(*j.end.parked))
                target = *j.end.parked;
            else if (!stops_.empty()) {
                const auto stop = nearest_stop(target);
                if (usable(stop))
                    target = stop;
            }
        }
        if (target == j.end.node || (!finish && target == to))
            return false;

        std::array choices{Mode::Car, Mode::Bus, Mode::Taxi};
        std::shuffle(choices.begin(), choices.end(), rng_);
        bool reached = false;
        for (auto mode : choices) {
            // A new bus service requires a real stop and a fresh wait. Cutting
            // a single taxi or car ride in two would not be a transfer.
            if ((mode == previous && mode != Mode::Bus) || (mode == Mode::Car && !j.end.parked))
                continue;
            auto next = j;
            const bool ok = mode == Mode::Car   ? drive(next, target, finish)
                            : mode == Mode::Bus ? bus(next, target, finish)
                                                : road(next, target, Mode::Taxi);
            if (ok && (finish || next.end.node != to)) {
                j = std::move(next);
                previous = mode;
                reached = true;
                break;
            }
        }
        if (!reached)
            return false;
    }
    return true;
}

bool JourneyPlanner::metro(Journey &j, uint32_t to, uint32_t rides) {
    const auto &stations = g_.metro.stations;
    if (stations.size() < 2)
        return false;
    auto nearest = [&](uint32_t node) {
        uint32_t best = 0;
        for (uint32_t i = 1; i < stations.size(); ++i)
            if (distance(node, stations[i].node) < distance(node, stations[best].node))
                best = i;
        return best;
    };
    const auto first = nearest(j.end.node), last = nearest(to);
    const auto &a = stations[first], &b = stations[last];
    if (first == last || distance(j.end.node, a.node) > 5000 || distance(b.node, to) > 5000)
        return false;
    const auto path = g_.metro.path(first, last);
    const uint32_t tickets = 1 + path.transfers;
    if (path.stations.size() < 2 || tickets > rides)
        return false;
    const uint32_t surface = rides - tickets;
    const auto before = distance(j.end.node, a.node), after = distance(b.node, to);
    // Reserve enough boardings for both sides. A station at the origin or
    // destination needs no feeder, and a short connection can be walked.
    const uint32_t min_before = before > 1200;
    const uint32_t min_after = after > 1200;
    if (surface < min_before + min_after)
        return false;
    const auto share = before + after > 0 ? before / (before + after) : 0.;
    const uint32_t access =
        std::clamp<uint32_t>(std::lround(surface * share), min_before, surface - min_after);
    if (!connect(j, a.node, access))
        return false;
    auto &time = j.end.available;
    auto access_ms = [&](const auto &station) {
        const auto length = meters(g_.nodes[station.node].point, station.point);
        return std::llround(1000 * travel_seconds(Mode::Walk, 0, length));
    };
    time += access_ms(a);
    if (!service_open(time))
        return false;
    j.boardings += tickets;
    for (size_t i = 0; i < path.segment_s.size(); ++i) {
        if (i && path.lines[i - 1] != path.lines[i])
            ++j.legs;
        const auto duration = std::llround(path.segment_s[i] * 1000);
        j.steps.push_back({0, no_road, time, time + duration, Mode::Metro, 0, j.legs,
                           path.stations[i], path.stations[i + 1]});
        time += duration;
    }
    ++j.legs;
    j.distance_m += path.distance_m;
    j.end.node = b.node;
    time += access_ms(b);
    return connect(j, to, surface - access);
}

std::optional<Journey> JourneyPlanner::plan(Traveller start, uint32_t to, bool refuel) {
    if (start.node == to)
        return {};
    const auto direct = g_.path(start.node, to);
    if (direct.empty()) {
        // The only connection may require a particular number of metro lines.
        if (!refuel) {
            for (uint32_t rides = 1; rides <= max_boardings_; ++rides) {
                Journey j{start, {}};
                if (metro(j, to, rides))
                    return j;
            }
        }
        return {};
    }
    const double length = g_.path_length(direct);
    double driving_s = 0;
    for (auto id : direct) {
        const auto &e = g_.edges[id];
        driving_s += travel_seconds(Mode::Car, e.speed, e.length);
    }
    auto reasonable = [&](const Journey &j) {
        return j.distance_m <= length * 1.6 + 800 &&
               j.end.available - start.available <= (driving_s * 3 + 1800) * 1000;
    };
    if (refuel) {
        Journey j{start, {}};
        if (drive(j, to, false) && reasonable(j))
            return j;
        return {};
    }

    // One ride means zero transfers. Try fewer boardings if the sampled
    // itinerary cannot be completed, always starting from the original state.
    const uint32_t requested = std::uniform_int_distribution<uint32_t>(1, max_boardings_)(rng_);
    for (uint32_t rides = requested; rides > 0; --rides) {
        if (rides == 1 && length <= 2200 && rng_() % 2 == 0) {
            Journey walk{start, {}};
            if (road(walk, to, Mode::Walk, 2200) && reasonable(walk))
                return walk;
        }
        const bool metro_first = rng_() % 2 == 0;
        for (bool use_metro : {metro_first, !metro_first}) {
            Journey j{start, {}};
            const bool ok =
                use_metro ? length >= 600 && metro(j, to, rides) : connect(j, to, rides);
            if (ok && j.boardings == rides && reasonable(j))
                return j;
        }
    }
    // A detour to a stop or a parked car can exceed the trip limits.
    for (auto mode : {Mode::Taxi, Mode::Walk}) {
        Journey j{start, {}};
        if (road(j, to, mode, mode == Mode::Walk ? 2200 : 1e9) && reasonable(j))
            return j;
    }
    return {};
}
} // namespace trassa
