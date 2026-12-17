#include "common/travel.hpp"
#include "sim/journey.hpp"
#include "sim/simulator.hpp"

#include <filesystem>
#include <gtest/gtest.h>

namespace {
using namespace trassa;
using Mode = TravelMode;

class SimulationTest : public testing::Test {
  protected:
    RoadGraph graph;
    SimConfig config;
    void SetUp() override {
        // Bus stops every ~940 m, three metro stations on two connected lines.
        auto point = [](int i) { return Json{{"lat", 55.6}, {"lon", 37.6 + i * .005}}; };
        Json nodes = Json::array(), edges = Json::array(), pois = Json::array();
        for (int i = 0; i <= 18; ++i) {
            auto node = point(i);
            node["node_id"] = i;
            nodes.push_back(node);
            if (i)
                edges.push_back({{"src", i - 1}, {"dst", i}, {"maxspeed_kmh", 50}});
            if (i % 3 == 0) {
                node["type"] = "transit";
                node["name"] = "Автобус " + std::to_string(i);
                pois.push_back(node);
            }
        }
        auto fuel = point(2);
        fuel.update({{"type", "fuel"}, {"name", "АЗС"}});
        pois.push_back(fuel);
        auto shop = point(17);
        shop.update({{"type", "store"}, {"name", "Магазин"}});
        pois.push_back(shop);
        const auto file = std::filesystem::temp_directory_path() /
                          ("trassa-simulation-" + std::to_string(std::random_device{}()) + ".json");
        std::ofstream(file) << Json{{"nodes", nodes}, {"edges", edges}};
        graph.load(file.string());
        std::filesystem::remove(file);
        graph.places = {{"residential", Json::array({point(0)})},
                        {"employment", Json::array({point(18)})},
                        {"pois", pois}};
        Json stations = Json::array();
        for (int i : {4, 10, 14}) {
            auto station = point(i);
            station["name"] = "Метро " + std::to_string(i);
            stations.push_back(station);
        }
        graph.metro.load(graph, {{"stations", stations},
                                 {"lines", Json::array({{{"name", "A"}, {"stations", {0, 1}}},
                                                        {{"name", "B"}, {"stations", {1, 2}}}})}});
        config.agents = 120;
        config.days = 2;
        config.cameras = 5;
        config.max_transfers = 3;
        config.noise = 0;
        config.detection = 1;
    }
    std::shared_ptr<Dataset> run() {
        MappingEngine mapping(std::string(TRASSA_SOURCE_DIR) + "/config/mappings.json", "seed");
        return simulate(graph, mapping, config, "seed", [](double, const auto &) {});
    }
};

TEST(Travel, BaseRoadAndModeSpeeds) {
    EXPECT_DOUBLE_EQ(speed_kmh(Mode::Walk, 60), 5.4);
    EXPECT_DOUBLE_EQ(speed_kmh(Mode::Metro, 0), 42);
    for (const double limit : {4., 30., 80.}) {
        EXPECT_DOUBLE_EQ(speed_kmh(Mode::Car, limit), limit);
        EXPECT_DOUBLE_EQ(speed_kmh(Mode::Taxi, limit), limit);
        EXPECT_DOUBLE_EQ(speed_kmh(Mode::Bus, limit), std::min(35., limit * .8));
        EXPECT_LT(speed_kmh(Mode::Bus, limit), speed_kmh(Mode::Car, limit));
    }
}

TEST_F(SimulationTest, MetroConnectsStationsEvenWithoutRoadConnection) {
    // Removing the road at the interchange does not break the two metro lines.
    boost::clear_out_edges(10, graph.graph);
    ASSERT_TRUE(graph.path(4, 14).empty());
    std::mt19937_64 rng(42);
    const Traveller start{4, parse_time("2026-10-13T08:00:00+03:00"), std::nullopt};
    JourneyPlanner no_change(graph, {}, 0, rng);
    EXPECT_FALSE(no_change.plan(start, 14, false));
    JourneyPlanner one_change(graph, {}, 1, rng);
    const auto trip = one_change.plan(start, 14, false);
    ASSERT_TRUE(trip);
    ASSERT_EQ(trip->steps.size(), 2U);
    EXPECT_EQ(trip->steps.front().mode, Mode::Metro);
    EXPECT_EQ(trip->steps.back().mode, Mode::Metro);
    EXPECT_EQ(trip->boardings, 2U);
    EXPECT_EQ(trip->end.node, 14U);
}

TEST_F(SimulationTest, ConnectedTripsRespectParkingAndTransferBudget) {
    for (uint32_t limit : {0, 1, 2, 3, 6}) {
        config.max_transfers = limit;
        const auto d = run();
        std::map<uint64_t, uint32_t> location, parked;
        std::map<uint64_t, int64_t> available;
        for (const auto &a : d->agents) {
            location[a.entity] = a.home;
            if (a.owns_car)
                parked[a.entity] = a.home;
        }
        std::map<uint32_t, std::set<uint32_t>> rides;
        std::map<uint32_t, std::set<Mode>> modes;
        for (const auto &t : d->truth) {
            EXPECT_GE(t.enter, available[t.agent]);
            EXPECT_GT(t.exit, t.enter);
            available[t.agent] = t.exit;
            auto node = [&](uint32_t x) {
                return t.mode == Mode::Metro ? graph.metro.stations.at(x).node : x;
            };
            EXPECT_EQ(location[t.agent], node(t.from_node));
            location[t.agent] = node(t.to_node);
            modes[t.trip].insert(t.mode);
            if (t.mode != Mode::Walk)
                rides[t.trip].insert(t.leg);
            if (t.mode == Mode::Car) {
                ASSERT_TRUE(parked.contains(t.agent));
                EXPECT_EQ(parked[t.agent], t.from_node);
                parked[t.agent] = t.to_node;
            }
            if (t.mode == Mode::Metro) {
                EXPECT_EQ(t.edge, no_road);
                EXPECT_EQ(std::abs(int(t.to_node) - int(t.from_node)), 1);
            } else {
                const auto &e = graph.edges.at(t.edge);
                EXPECT_EQ(t.from_node, e.src);
                EXPECT_EQ(t.to_node, e.dst);
                const double seconds = travel_seconds(t.mode, e.speed, e.length);
                EXPECT_NEAR((t.exit - t.enter) / 1000., seconds, .001);
                if (t.mode == Mode::Bus)
                    EXPECT_GT(seconds, travel_seconds(Mode::Car, e.speed, e.length));
            }
        }
        std::set<size_t> seen;
        for (const auto &[id, boardings] : rides) {
            EXPECT_LE(boardings.size(), limit + 1);
            seen.insert(boardings.size() - 1);
        }
        for (uint32_t changes = 0; changes <= limit; ++changes)
            EXPECT_TRUE(seen.contains(changes)) << changes;
        EXPECT_TRUE(std::any_of(modes.begin(), modes.end(), [](const auto &trip) {
            return trip.second.contains(Mode::Walk) && trip.second.size() > 1;
        }));
    }
}

TEST_F(SimulationTest, LongTripsCanCombineSurfaceRidesAndCollectAParkedCar) {
    // No metro. A car left halfway down the road must first be reached by
    // another mode. Bus stops are deliberately offset from some transfer points.
    graph.metro = {};
    std::vector<Observer> stops;
    for (uint32_t node = 0; node <= 18; node += 3) {
        Observer stop;
        stop.type = "transit";
        stop.point = graph.nodes[node].point;
        stop.radius_m = 10;
        stops.push_back(stop);
    }
    std::mt19937_64 rng(42);
    JourneyPlanner planner(graph, stops, 6, rng);
    const Traveller start{0, parse_time("2026-10-13T08:00:00+03:00"), 9};
    bool picked_up = false, mixed = false;
    std::set<uint32_t> changes;
    for (int attempt = 0; attempt < 256; ++attempt) {
        const auto trip = planner.plan(start, 18, false);
        ASSERT_TRUE(trip);
        EXPECT_EQ(trip->end.node, 18U);
        auto parked = start.parked;
        std::vector<Mode> rides;
        const Trace *previous = nullptr;
        for (const auto &step : trip->steps) {
            if (previous) {
                EXPECT_EQ(previous->to_node, step.from_node);
                EXPECT_LE(previous->exit, step.enter);
                if (previous->mode == Mode::Walk && step.mode == Mode::Walk)
                    EXPECT_NE(previous->from_node, step.to_node);
            }
            if (step.mode == Mode::Car) {
                EXPECT_EQ(parked, step.from_node);
                parked = step.to_node;
                picked_up = true;
            }
            if (step.mode != Mode::Walk && (!previous || previous->leg != step.leg)) {
                if (!rides.empty() && rides.back() == step.mode)
                    EXPECT_EQ(step.mode, Mode::Bus);
                if (step.mode == Mode::Bus) {
                    EXPECT_EQ(step.from_node % 3, 0U);
                    EXPECT_GE(step.enter - (previous ? previous->exit : start.available), 120000);
                }
                rides.push_back(step.mode);
            }
            previous = &step;
        }
        EXPECT_EQ(trip->end.parked, parked);
        ASSERT_EQ(trip->boardings, rides.size());
        ASSERT_GE(trip->boardings, 1U);
        changes.insert(trip->boardings - 1);
        if (std::find(rides.begin(), rides.end(), Mode::Bus) != rides.end() &&
            std::find(rides.begin(), rides.end(), Mode::Taxi) != rides.end())
            mixed = true;
    }
    EXPECT_TRUE(picked_up);
    EXPECT_TRUE(mixed);
    EXPECT_EQ(changes, (std::set<uint32_t>{0, 1, 2, 3, 4, 5, 6}));
}

TEST_F(SimulationTest, ClosedServicesDoNotTurnOneTaxiRideIntoSeveralTransfers) {
    std::mt19937_64 rng(17);
    const auto observers = place_observers(graph, 5, rng, 1);
    JourneyPlanner planner(graph, observers, 6, rng);
    const Traveller night{0, parse_time("2026-10-13T02:00:00+03:00"), std::nullopt};
    for (int i = 0; i < 16; ++i) {
        const auto trip = planner.plan(night, 18, false);
        ASSERT_TRUE(trip);
        EXPECT_EQ(trip->boardings, 1U);
        EXPECT_EQ(trip->end.node, 18U);
        EXPECT_FALSE(trip->end.parked);
        EXPECT_TRUE(std::all_of(trip->steps.begin(), trip->steps.end(),
                                [](const Trace &t) { return t.mode == Mode::Taxi; }));
    }
}

TEST_F(SimulationTest, PedestrianOnlyTripDoesNotRequireAnyBoarding) {
    std::mt19937_64 rng(42);
    JourneyPlanner planner(graph, {}, 6, rng);
    for (auto id : graph.path(0, 3))
        graph.edges.at(id).road_class = "footway";
    const Traveller start{0, parse_time("2026-10-13T08:00:00+03:00"), 0};
    for (int i = 0; i < 16; ++i) {
        const auto trip = planner.plan(start, 3, false);
        ASSERT_TRUE(trip);
        EXPECT_EQ(trip->boardings, 0U);
        EXPECT_EQ(trip->end.node, 3U);
        EXPECT_EQ(trip->end.parked, 0U);
    }
}

TEST_F(SimulationTest, DriverWalksBackToTheExactParkingNodeBeforeLeaving) {
    std::mt19937_64 rng(42);
    JourneyPlanner planner(graph, {}, 0, rng);
    Traveller traveller{0, parse_time("2026-10-13T08:00:00+03:00"), 0};
    const auto outbound = planner.plan(traveller, 2, true);
    ASSERT_TRUE(outbound);
    ASSERT_EQ(outbound->end.parked, 2U);

    // The car stays at the station while the owner walks away.
    traveller = outbound->end;
    traveller.node = 3;
    traveller.available += 86400000;
    const auto back = planner.plan(traveller, 0, true);
    ASSERT_TRUE(back);
    ASSERT_GE(back->steps.size(), 2U);
    EXPECT_EQ(back->steps[0].mode, Mode::Walk);
    EXPECT_EQ(back->steps[0].from_node, 3U);
    EXPECT_EQ(back->steps[0].to_node, 2U);
    EXPECT_EQ(back->steps[1].mode, Mode::Car);
    EXPECT_EQ(back->steps[1].from_node, 2U);
    EXPECT_EQ(back->steps[1].enter, back->steps[0].exit);
    EXPECT_EQ(back->end.parked, 0U);
    EXPECT_EQ(back->boardings, 1U);

    // Proximity alone does not grant access if the approach is not walkable.
    graph.edges.at(graph.path(3, 2).front()).road_class = "motorway";
    EXPECT_FALSE(planner.plan(traveller, 0, true));
    const auto taxi = planner.plan(traveller, 0, false);
    ASSERT_TRUE(taxi);
    EXPECT_EQ(taxi->end.parked, 2U);
    EXPECT_TRUE(std::all_of(taxi->steps.begin(), taxi->steps.end(),
                            [](const Trace &t) { return t.mode == Mode::Taxi; }));
}

TEST_F(SimulationTest, TaxiAndTransitNeverIdentifyAPassengerByPlateOrFuel) {
    config.car_share = 0;
    const auto d = run();
    EXPECT_EQ(d->source_counts[0], 0);
    EXPECT_EQ(d->source_counts[1], 0);
    std::set<Mode> modes;
    std::set<uint32_t> metro_trips;
    for (const auto &t : d->truth) {
        modes.insert(t.mode);
        if (t.mode == Mode::Metro)
            metro_trips.insert(t.trip);
    }
    EXPECT_TRUE(modes.contains(Mode::Taxi));
    EXPECT_TRUE(modes.contains(Mode::Bus));
    ASSERT_FALSE(metro_trips.empty());
    size_t entries = 0, exits = 0, boardings = 0;
    std::set<std::string> inside;
    for (const auto &o : d->observations) {
        if (o.source_id != 6)
            continue;
        const auto &observer = d->observers.at(o.device_id - 1);
        EXPECT_EQ(o.meta.at("stop_code"), observer.code);
        if (o.meta.at("mode") == "bus") {
            ++boardings;
            EXPECT_EQ(o.meta.at("validation"), "boarding");
            EXPECT_LT(observer.station, 0);
            continue;
        }
        EXPECT_EQ(o.meta.at("mode"), "metro");
        ASSERT_EQ(o.meta.at("station"), observer.station);
        EXPECT_TRUE(o.edge_candidates.empty());
        const auto &station = graph.metro.stations.at(observer.station);
        EXPECT_DOUBLE_EQ(o.lat, station.point.lat);
        EXPECT_DOUBLE_EQ(o.lon, station.point.lon);
        if (o.meta.at("validation") == "entry") {
            ++entries;
            EXPECT_TRUE(inside.insert(o.ext_id).second);
        } else {
            EXPECT_EQ(o.meta.at("validation"), "exit");
            ++exits;
            EXPECT_EQ(inside.erase(o.ext_id), 1U);
        }
    }
    EXPECT_GT(boardings, 0U);
    EXPECT_EQ(entries, metro_trips.size());
    EXPECT_EQ(exits, entries);
    EXPECT_TRUE(inside.empty());
}

TEST_F(SimulationTest, RefuellingRequiresDriverAndDetectionDoesNotChangeTrips) {
    config.car_share = 1;
    const auto all = run();
    ASSERT_GT(all->source_counts[0], 0U);
    ASSERT_GT(all->source_counts[1], 0U);
    for (const auto &o : all->observations) {
        if (o.source_id == 1)
            EXPECT_EQ(o.meta.at("speed_kmh"), 50);
        if (o.source_id != 2)
            continue;
        auto entity = all->truth_identity.at(o.ext_id);
        EXPECT_TRUE(std::any_of(all->truth.begin(), all->truth.end(), [&](const auto &t) {
            return t.agent == entity && t.mode == Mode::Car && t.to_node == 2 &&
                   t.exit >= o.ts_ms && t.exit - o.ts_ms < 1000;
        }));
    }
    config.detection = 0;
    const auto none = run();
    EXPECT_EQ(none->source_counts[0], 0U);
    ASSERT_EQ(none->truth.size(), all->truth.size());
    for (size_t i = 0; i < all->truth.size(); ++i) {
        EXPECT_EQ(none->truth[i].mode, all->truth[i].mode);
        EXPECT_EQ(none->truth[i].edge, all->truth[i].edge);
        EXPECT_EQ(none->truth[i].enter, all->truth[i].enter);
    }
}
} // namespace
