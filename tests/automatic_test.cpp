#include "common/travel.hpp"
#include "route.hpp"
#include <filesystem>
#include <gtest/gtest.h>

namespace trassa {
namespace {
class AutomaticTest : public testing::Test {
  protected:
    RoadGraph graph;
    Dataset data;
    const int64_t noon = parse_time("2026-10-13T12:00:00+03:00");
    void SetUp() override {
        // One-way fork with a shorter northern and a slightly longer southern path.
        const auto network = Json::parse(R"({
            "nodes": [
                {"node_id":0,"lat":55.6,"lon":37.600},
                {"node_id":1,"lat":55.6,"lon":37.601},
                {"node_id":2,"lat":55.601,"lon":37.604},
                {"node_id":3,"lat":55.5985,"lon":37.604},
                {"node_id":4,"lat":55.6,"lon":37.607},
                {"node_id":5,"lat":55.6,"lon":37.608}
            ],
            "edges": [
                {"src":0,"dst":1,"oneway":true},
                {"src":1,"dst":2,"oneway":true},
                {"src":2,"dst":4,"oneway":true},
                {"src":1,"dst":3,"oneway":true},
                {"src":3,"dst":4,"oneway":true},
                {"src":4,"dst":5,"oneway":true}
            ]
        })");
        const auto file = std::filesystem::temp_directory_path() /
                          ("trassa-fork-" + std::to_string(std::random_device{}()) + ".json");
        std::ofstream(file) << network;
        graph.load(file.string());
        std::filesystem::remove(file);

        Observation first;
        first.entity_id = 1;
        first.source_id = 1;
        first.device_id = 1;
        first.ts_ms = noon;
        first.lat = 55.6;
        first.lon = 37.6005;
        first.edge_candidates = {0};
        first.accuracy_m = 5;
        first.confidence = .95;
        auto last = first;
        last.device_id = 2;
        last.ts_ms += 120000;
        last.lon = 37.6075;
        last.edge_candidates = {5};
        data.observations = {first, last};
        data.by_entity[1] = {0, 1};
    }
    Observer camera() const {
        Observer s;
        s.type = "camera";
        s.id = 3;
        s.point = {55.6005, 37.6025}; // inside northern edge, not at a graph vertex
        s.p_detect = .95;
        s.radius_m = 10;
        s.active_from = noon;
        s.active_to = noon + 120000;
        return s;
    }
    Json route() const {
        return reconstruct(data, graph, 1, noon - 6 * 3600000, noon + 6 * 3600000);
    }
};

TEST_F(AutomaticTest, LongGapProducesContinuousDifferentHypothesesWithoutAStop) {
    auto before = route();
    data.observations[1].ts_ms = noon + 3 * 3600000;
    const auto result = route();
    ASSERT_EQ(result["long_gaps"], 1);
    ASSERT_EQ(result["unresolved"], 0);
    EXPECT_LT(result["confidence"], before["confidence"]);
    ASSERT_EQ(result["variants"].size(), 2);
    EXPECT_NE(result["variants"][0]["geojson"]["features"][0]["geometry"],
              result["variants"][1]["geojson"]["features"][0]["geometry"]);
    for (const auto &v : result["variants"]) {
        const auto &features = v["geojson"]["features"];
        ASSERT_EQ(features.size(), 1);
        EXPECT_EQ(features[0]["geometry"]["type"], "LineString");
        const auto &coords = features[0]["geometry"]["coordinates"];
        EXPECT_NEAR(coords.front()[0].get<double>(), 37.6005, 1e-8);
        EXPECT_NEAR(coords.back()[0].get<double>(), 37.6075, 1e-8);
        EXPECT_EQ(features[0]["properties"]["uncertain"], true);
        EXPECT_EQ(features[0]["properties"]["elapsed_s"], 10800);
        EXPECT_GT(v["gaps"][0]["slack_s"].get<double>(), 10000);
    }
    data.observations[1].ts_ms = noon + 2 * 3600000;
    EXPECT_EQ(route()["long_gaps"], 0);
}

TEST_F(AutomaticTest, AnImpossibleConnectionIsNotDrawnAcrossTheGap) {
    std::swap(data.observations[0], data.observations[1]);
    data.observations[0].ts_ms = noon;
    data.observations[1].ts_ms = noon + 3 * 3600000;
    const auto result = route();
    EXPECT_EQ(result["long_gaps"], 1);
    EXPECT_EQ(result["unresolved"], 1);
    EXPECT_TRUE(result["geojson"]["features"].empty());
    EXPECT_TRUE(result["edge_ids"].empty());
}

TEST_F(AutomaticTest, UnreportedPassCanChangeTheBestRoute) {
    auto initial = route();
    ASSERT_EQ(initial["edge_ids"], Json::array({0, 1, 2, 5}));
    data.observers = {camera()};
    auto missed = route();
    EXPECT_EQ(missed["edge_ids"], Json::array({0, 3, 4, 5}));
    ASSERT_EQ(missed["variants"].size(), 2);
    const auto &penalized = missed["variants"][1];
    EXPECT_EQ(penalized["edge_ids"], initial["edge_ids"]);
    EXPECT_NEAR(penalized["miss_loss"].get<double>(), -std::log(.05), 1e-6);
    EXPECT_LT(penalized["confidence"], initial["confidence"]);
    data.observers[0].p_detect = .01;
    auto low = route();
    EXPECT_EQ(low["edge_ids"], initial["edge_ids"]);
    EXPECT_GT(low["score"], initial["score"]);
    EXPECT_LT(low["miss_loss"], penalized["miss_loss"]);
    // A positive reading affects the likelihood independently of its coordinate precision.
    data.observations[1].p_detect = .5;
    EXPECT_NEAR(route()["score"].get<double>() - low["score"].get<double>(), std::log(2.), 1e-6);
}

TEST_F(AutomaticTest, SilenceOutsideCoverageIsNeutral) {
    const auto initial = route();
    auto idle = camera(), far = camera(), off = camera(), hit = camera(), clipped = camera();
    idle.active_to = noon;
    idle.active_from = noon - 1000;
    far.point.lat += .1;
    off.enabled = false;
    hit.id = 1;
    clipped.point = graph.nodes[0].point; // before the observed start of edge 0
    data.observers = {idle, far, off, hit, clipped};
    EXPECT_EQ(route(), initial);
    for (auto &o : data.observations)
        o.source_id = 5;
    data.observers = {camera()};
    const auto no_plate = route();
    EXPECT_EQ(no_plate["miss_loss"], 0);
    EXPECT_EQ(no_plate["geojson"]["features"][0]["properties"]["mode"], "road");
}

TEST_F(AutomaticTest, OneCameraPassIsNotChargedTwiceAtAnIntermediateCellFix) {
    auto zone = camera();
    zone.p_detect = .5;
    data.observers = {zone};
    Observation cell;
    cell.entity_id = 1;
    cell.source_id = 5;
    cell.geom_kind = GeomKind::Zone;
    cell.ts_ms = noon + 60000;
    cell.lat = zone.point.lat;
    cell.lon = zone.point.lon;
    cell.accuracy_m = 5;
    cell.edge_candidates = {1};
    data.observations.push_back(cell);
    data.by_entity[1] = {0, 2, 1};
    const auto result = route();
    ASSERT_EQ(result["geojson"]["features"].size(), 2);
    EXPECT_NEAR(result["miss_loss"].get<double>(), -std::log(.5), 1e-6);
    EXPECT_EQ(result["geojson"]["features"][1]["properties"]["miss_loss"], 0);
}

TEST_F(AutomaticTest, TimeOfDayDoesNotAffectSpeedAndBusIsSlowerThanCar) {
    const auto midday = route();
    ASSERT_GT(midday["duration_s"].get<double>(), 0);
    EXPECT_NEAR(midday["duration_s"].get<double>(), midday["distance_m"].get<double>() * 3.6 / 50,
                .001);
    for (auto &o : data.observations)
        o.ts_ms -= 4 * 3600000;
    const auto morning = route();
    EXPECT_EQ(morning["duration_s"], midday["duration_s"]);
    EXPECT_EQ(morning["edge_ids"], midday["edge_ids"]);
    data.observations[0].source_id = 6;
    data.observations[0].meta = {{"mode", "bus"}, {"validation", "boarding"}};
    data.observations[1].source_id = 5;
    const auto bus = route();
    ASSERT_EQ(bus["geojson"]["features"].size(), 1);
    EXPECT_EQ(bus["geojson"]["features"][0]["properties"]["mode"], "bus");
    EXPECT_EQ(bus["edge_ids"], morning["edge_ids"]);
    EXPECT_GT(bus["duration_s"], morning["duration_s"]);
    EXPECT_NEAR(bus["duration_s"].get<double>(), bus["distance_m"].get<double>() * 3.6 / 35, .001);
    for (auto &o : data.observations)
        o.ts_ms += 9 * 3600000;
    EXPECT_EQ(route()["duration_s"], bus["duration_s"]);
}

TEST_F(AutomaticTest, SubwayValidationsUseStationGraphEvenWithIntermediateCellFix) {
    graph.metro.load(graph, Json::parse(R"({
        "stations":[
            {"name":"A","lat":55.600,"lon":37.600},
            {"name":"B","lat":55.604,"lon":37.602},
            {"name":"C","lat":55.600,"lon":37.608}
        ],
        "lines":[{"name":"red","stations":[0,1]},{"name":"blue","stations":[1,2]}]
    })"));
    for (auto &o : data.observations) {
        o.edge_candidates.clear();
        o.source_id = 6;
    }
    data.observations[0].meta = {{"mode", "metro"}, {"validation", "entry"}, {"station", 0}};
    data.observations[1].meta = {{"mode", "metro"}, {"validation", "exit"}, {"station", 2}};
    data.observations[1].ts_ms = noon + 600000;
    Observation cell;
    cell.source_id = 5;
    cell.ts_ms = noon + 240000;
    cell.lat = 55.601;
    cell.lon = 37.604;
    cell.geom_kind = GeomKind::Zone;
    cell.edge_candidates = {1};
    data.observations.push_back(cell);
    data.by_entity[1] = {0, 2, 1};
    const auto result = route();
    ASSERT_EQ(result["anchors"].size(), 2);
    EXPECT_EQ(result["anchors"][0]["station"], "A");
    EXPECT_EQ(result["anchors"][1]["station"], "C");
    EXPECT_TRUE(result["edge_ids"].empty());
    ASSERT_EQ(result["geojson"]["features"].size(), 1);
    const auto &segment = result["geojson"]["features"][0];
    EXPECT_EQ(segment["geometry"]["coordinates"][1], Json::array({37.602, 55.604}));
    EXPECT_EQ(segment["properties"]["mode"], "metro");
    EXPECT_EQ(segment["properties"]["transfers"], 1);
    EXPECT_NO_THROW(locate(data, graph, 1, noon + 700000));
    data.observations[1].ts_ms = noon + 300000;
    EXPECT_EQ(route()["unresolved"], 1);
}
} // namespace
} // namespace trassa
