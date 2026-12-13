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
    if (path.empty() || g_.path_length(path) > limit_m)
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
        const int64_t duration = std::max(1LL, std::llround(
            1000 * travel_seconds(mode, edge.speed, edge.length, time)));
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

bool JourneyPlanner::bus(Journey &j, uint32_t to, uint32_t budget) {
    if (!budget || stops_.size() < 2)
        return false;
    auto nearest = [&](uint32_t node) {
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
    };
    const auto first = nearest(j.end.node), last = nearest(to);
    if (first == last || distance(j.end.node, first) > 1000 || distance(last, to) > 1000 ||
        !road(j, first, Mode::Walk, 1250))
        return false;
    // Without a timetable, model changes of bus service only at actual stops
    // encountered on the road corridor, with enough distance on either side.
    auto path = g_.path(first, last);
    double remaining = g_.path_length(path), leg = 0;
    if (remaining < 450)
        return false;
    for (auto id : path) {
        const auto &e = g_.edges[id];
        remaining -= e.length;
        leg += e.length;
        if (budget > 1 && leg >= 900 && remaining >= 900 && stops_.contains(e.dst) &&
            rng_() % 3 == 0) {
            if (!road(j, e.dst, Mode::Bus))
                return false;
            --budget;
            leg = 0;
        }
    }
    return road(j, last, Mode::Bus) && road(j, to, Mode::Walk, 1250);
}

bool JourneyPlanner::connect(Journey &j, uint32_t to, uint32_t budget) {
    const double d = distance(j.end.node, to);
    if (d <= 1200) {
        auto on_foot = j;
        if (road(on_foot, to, Mode::Walk, 1400)) {
            j = std::move(on_foot);
            return true;
        }
    }
    if (!budget)
        return false;
    if (j.end.parked && rng_() % 3 != 0) {
        auto car = j;
        if (drive(car, to, false)) {
            j = std::move(car);
            return true;
        }
    }
    if (rng_() % 2 == 0) {
        auto feeder = j;
        if (bus(feeder, to, budget)) {
            j = std::move(feeder);
            return true;
        }
    }
    return road(j, to, Mode::Taxi);
}

bool JourneyPlanner::metro(Journey &j, uint32_t to) {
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
    if (path.stations.size() < 2 || tickets > max_boardings_)
        return false;
    if (!connect(j, a.node, max_boardings_ - tickets))
        return false;
    auto &time = j.end.available;
    auto access_ms = [&](const auto &station) {
        return std::llround(meters(g_.nodes[station.node].point, station.point) * 3600 /
                            speed_kmh(Mode::Walk, 0, time));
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
    return connect(j, to, max_boardings_ - j.boardings);
}

std::optional<Journey> JourneyPlanner::plan(Traveller start, uint32_t to, bool refuel) {
    if (start.node == to)
        return {};
    const auto direct = g_.path(start.node, to);
    // Disconnected road components may still be linked by the underground.
    if (direct.empty()) {
        Journey j{start, {}};
        if (!refuel && metro(j, to) && j.boardings <= max_boardings_)
            return j;
        return {};
    }
    const double length = g_.path_length(direct);
    double driving_s = 0;
    for (auto id : direct) {
        const auto &e = g_.edges[id];
        driving_s += travel_seconds(Mode::Car, e.speed, e.length,
                                    start.available + std::llround(driving_s * 1000));
    }
    std::vector<Mode> choices;
    if (refuel)
        choices = {Mode::Car};
    else {
        if (length <= 2200)
            choices.push_back(Mode::Walk);
        if (start.parked && distance(start.node, *start.parked) <= 900)
            choices.push_back(Mode::Car);
        if (length >= 600 && service_open(start.available)) {
            choices.push_back(Mode::Bus);
            choices.push_back(Mode::Metro);
        }
        std::shuffle(choices.begin(), choices.end(), rng_);
        // Taxi is always available, but most short trips are covered on foot.
        if (rng_() % 5 == 0 && length >= 600)
            choices.insert(choices.begin(), Mode::Taxi);
        else
            choices.push_back(Mode::Taxi);
    }
    for (auto mode : choices) {
        Journey j{start, {}};
        const bool ok = mode == Mode::Car     ? drive(j, to, !refuel)
                        : mode == Mode::Bus   ? bus(j, to, max_boardings_)
                        : mode == Mode::Metro ? metro(j, to)
                                              : road(j, to, mode);
        if (ok && j.boardings <= max_boardings_ && j.distance_m <= length * 1.6 + 800 &&
            j.end.available - start.available <= (driving_s * 3 + 1800) * 1000)
            return j;
    }
    return {};
}
} // namespace trassa
