#include "common/types.hpp"
#include "flow.hpp"
#include "gis/graph.hpp"
#include "integration/linker.hpp"
#include "integration/mapping.hpp"
#include "route.hpp"
#include "sim/simulator.hpp"
#include <filesystem>
#include <gtest/gtest.h>
using namespace trassa;
class NetworkTest : public testing::Test {
  protected:
    RoadGraph graph;
    std::string file;
    void SetUp() override {
        file = "/tmp/trassa-test-network.json";
        Json nodes = Json::array(), edges = Json::array();
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
                nodes.push_back(
                    {{"node_id", y * 4 + x}, {"lat", 55.60 + y * .002}, {"lon", 37.69 + x * .003}});
        for (int i = 0; i < 16; ++i) {
            if (i % 4 < 3)
                edges.push_back({{"src", i},
                                 {"dst", i + 1},
                                 {"maxspeed_kmh", 50},
                                 {"name", "Каширское шоссе"},
                                 {"road_class", "primary"},
                                 {"oneway", false}});
            if (i < 12)
                edges.push_back({{"src", i},
                                 {"dst", i + 4},
                                 {"maxspeed_kmh", 50},
                                 {"name", "Городская улица"},
                                 {"road_class", "residential"},
                                 {"oneway", false}});
        }
        std::ofstream(file) << Json{{"nodes", nodes}, {"edges", edges}};
        graph.load(file);
    }
};
TEST(Time, TimezoneNormalization) {
    EXPECT_EQ(parse_time("2026-10-13T08:00:00+03:00"), parse_time("2026-10-13T05:00:00Z"));
    EXPECT_EQ(iso_time(parse_time("2026-10-13T05:00:00Z")), "2026-10-13T05:00:00Z");
    EXPECT_THROW(parse_time("bad"), std::invalid_argument);
}
TEST(Identity, HmacNotPlaintext) {
    auto a = pseudonym("SYN-123", "test-key");
    EXPECT_EQ(a.size(), 64);
    EXPECT_EQ(a, pseudonym("SYN-123", "test-key"));
    EXPECT_NE(a, pseudonym("SYN-123", "different"));
}
TEST(Statistics, ChapmanKnownPopulation) {
    auto c = chapman(49, 39, 19);
    EXPECT_DOUBLE_EQ(c.estimate, 99);
    EXPECT_GT(c.variance, 0);
    EXPECT_THROW(chapman(2, 3, 4), std::invalid_argument);
}
TEST(Config, RejectInvalidSizes) {
    EXPECT_THROW(parse_config({{"agents", 0}}), std::invalid_argument);
    EXPECT_THROW(parse_config({{"days", 8}}), std::invalid_argument);
    EXPECT_THROW(parse_config({{"scenario", "unknown"}}), std::invalid_argument);
}
TEST_F(NetworkTest, DirectedRouteConnectsEveryEdge) {
    auto ids = graph.path(0, 15);
    ASSERT_FALSE(ids.empty());
    EXPECT_EQ(graph.edges[ids.front()].src, 0);
    EXPECT_EQ(graph.edges[ids.back()].dst, 15);
    for (size_t i = 1; i < ids.size(); ++i)
        EXPECT_EQ(graph.edges[ids[i - 1]].dst, graph.edges[ids[i]].src);
    EXPECT_GT(graph.path_length(ids), 1000);
}
TEST_F(NetworkTest, SpatialIndexFindsKnownRoad) {
    auto p = graph.nodes[0].point;
    auto matches = graph.nearest_edges(p, 50);
    ASSERT_FALSE(matches.empty());
    EXPECT_NEAR(matches.front().second, 0, .01);
    EXPECT_EQ(h3_cell(p, 9), h3_cell(p, 9));
    EXPECT_NE(h3_cell(p, 9), h3_cell(p, 7));
}
TEST_F(NetworkTest, ManualRouteSortsPointsAndClipsRoadGeometry) {
    auto route = reconstruct_manual(
        graph, Json::array({
                   {{"lat", 55.60}, {"lon", 37.6919}, {"at", "2026-10-14T00:01:00+03:00"}},
                   {{"lat", 55.60}, {"lon", 37.6907}, {"at", "2026-10-13T23:59:00+03:00"}},
               }));
    ASSERT_FALSE(route.contains("error")) << route.dump();
    ASSERT_EQ(route["anchors"].size(), 2);
    EXPECT_EQ(route["anchors"][0]["ts_ms"], parse_time("2026-10-13T23:59:00+03:00"));
    EXPECT_EQ(route["anchors"][1]["ts_ms"], parse_time("2026-10-14T00:01:00+03:00"));
    const auto &features = route["geojson"]["features"];
    ASSERT_EQ(features.size(), 1);
    const auto &coords = features[0]["geometry"]["coordinates"];
    EXPECT_NEAR(coords.front()[0].get<double>(), 37.6907, 1e-8);
    EXPECT_NEAR(coords.back()[0].get<double>(), 37.6919, 1e-8);
    EXPECT_NEAR(route["distance_m"].get<double>(), meters({55.60, 37.6907}, {55.60, 37.6919}), 0.1);
}
TEST_F(NetworkTest, ManualRouteRejectsImpossibleMovementAndDuplicateTimes) {
    auto points = Json::array({
        {{"lat", 55.60}, {"lon", 37.6907}, {"at", "2026-10-13T08:00:00+03:00"}},
        {{"lat", 55.60}, {"lon", 37.6919}, {"at", "2026-10-13T08:00:01+03:00"}},
    });
    EXPECT_TRUE(reconstruct_manual(graph, points).contains("error"));
    points[1]["at"] = points[0]["at"];
    EXPECT_THROW(reconstruct_manual(graph, points), std::invalid_argument);
    points[1] = {{"lat", 0}, {"lon", 0}, {"at", "2026-10-13T08:01:00+03:00"}};
    EXPECT_TRUE(reconstruct_manual(graph, points).contains("error"));
}
TEST_F(NetworkTest, EvidenceRouteChoosesModesAndSkipsAnUnreliableObservation) {
    auto points = Json::array({
        {{"lat", 55.600},
         {"lon", 37.6902},
         {"at", "2026-10-13T10:00:00+03:00"},
         {"confidence", 1.0},
         {"accuracy_m", 5}},
        {{"lat", 55.600},
         {"lon", 37.6925},
         {"at", "2026-10-13T10:01:45+03:00"},
         {"confidence", 1.0},
         {"accuracy_m", 5}},
        {{"lat", 55.600},
         {"lon", 37.6925},
         {"at", "2026-10-13T10:03:45+03:00"},
         {"source", "fuel"},
         {"confidence", .98},
         {"accuracy_m", 5}},
        {{"lat", 55.606},
         {"lon", 37.6900},
         {"at", "2026-10-13T10:03:46+03:00"},
         {"source", "cell"},
         {"confidence", .15},
         {"accuracy_m", 25}},
        {{"lat", 55.606},
         {"lon", 37.6990},
         {"at", "2026-10-13T10:05:15+03:00"},
         {"confidence", 1.0},
         {"accuracy_m", 5}},
    });
    const auto route = reconstruct_evidence(graph, points, "auto");
    ASSERT_FALSE(route.contains("error")) << route.dump();
    ASSERT_EQ(route["used"], 4);
    EXPECT_EQ(route["anchors"][3]["used"], false);
    ASSERT_EQ(route["geojson"]["features"].size(), 3);
    const auto &features = route["geojson"]["features"];
    EXPECT_EQ(features[0]["properties"]["mode"], "walk");
    EXPECT_EQ(features[1]["properties"]["mode"], "stop");
    EXPECT_EQ(features[2]["properties"]["mode"], "car");
    EXPECT_TRUE(reconstruct_evidence(graph, points, "walk").contains("error"));
    points[2]["confidence"] = 1.0;
    points[3]["confidence"] = 1.0;
    EXPECT_TRUE(reconstruct_evidence(graph, points, "auto").contains("error"));
}
TEST_F(NetworkTest, EvidenceRouteValidatesReliabilityAndSupportsSimultaneousReports) {
    auto points = Json::array({
        {{"lat", 55.60}, {"lon", 37.691}, {"at", "2026-10-13T10:00:00+03:00"}, {"confidence", 1.0}},
        {{"lat", 55.60}, {"lon", 37.691}, {"at", "2026-10-13T07:00:00Z"}, {"confidence", 1.0}},
    });
    const auto route = reconstruct_evidence(graph, points, "auto");
    ASSERT_FALSE(route.contains("error"));
    EXPECT_EQ(route["geojson"]["features"][0]["properties"]["mode"], "stop");
    points[1]["confidence"] = 1.1;
    EXPECT_THROW(reconstruct_evidence(graph, points, "auto"), std::invalid_argument);
}
TEST_F(NetworkTest, NativeFormatsNormalizeSameTime) {
    MappingEngine m(std::string(TRASSA_SOURCE_DIR) + "/config/mappings.json", "test");
    Agent a;
    a.entity = 1;
    for (auto &v : a.ids)
        v = "SYN-ID";
    std::mt19937_64 rng(42);
    auto observers = place_observers(graph, 5, rng, .9);
    for (auto &s : observers) {
        s.skew_s = 0;
        s.error_rate = 0;
        int64_t t = parse_time("2026-10-13T08:00:00+03:00");
        auto raw = m.native_record(a, s, t, rng);
        auto o = m.apply(raw, s, "1");
        EXPECT_EQ(o.ts_ms, t) << s.type;
        EXPECT_EQ(o.ext_id, pseudonym("SYN-ID", "test"));
        EXPECT_EQ(o.obs_id, m.apply(raw, s, "1").obs_id);
    }
}
TEST_F(NetworkTest, SeedReproducesObservationsAndTruth) {
    MappingEngine m(std::string(TRASSA_SOURCE_DIR) + "/config/mappings.json", "test");
    SimConfig c;
    c.agents = 50;
    c.days = 1;
    c.cameras = 5;
    auto a = simulate(graph, m, c, "test", [](auto, auto) {});
    auto b = simulate(graph, m, c, "test", [](auto, auto) {});
    ASSERT_FALSE(a->observations.empty());
    EXPECT_EQ(a->fingerprint, b->fingerprint);
    EXPECT_EQ(a->truth.size(), b->truth.size());
    ASSERT_EQ(a->observations.size(), b->observations.size());
    for (size_t i = 0; i < a->observations.size(); ++i)
        EXPECT_EQ(observation_json(a->observations[i]), observation_json(b->observations[i]));
}
TEST_F(NetworkTest, SmallGroupsAreSuppressed) {
    Dataset d;
    d.start = parse_time("2026-10-13");
    d.end = d.start + 86400000;
    auto r = count_flow(d, graph, {{"segment", {{"area", "all"}}}});
    EXPECT_TRUE(r["suppressed"]);
    EXPECT_TRUE(r["people"].is_null());
    EXPECT_TRUE(r["by_hour"].empty());
}
TEST_F(NetworkTest, QualityUsesEveryTestDayForFlowRoutesAndIdentity) {
    Dataset d;
    d.config.days = 7;
    d.start = parse_time("2026-10-13T00:00:00+03:00");
    d.end = d.start + 7 * 86400000LL;
    d.agents.push_back(Agent{.entity = 1});
    const auto edge = graph.resolve({{"area", "kashira"}}).front();
    const auto point = graph.nodes[graph.edges[edge].src].point;
    d.truth_identity["tracked"] = 1;
    d.observations.push_back(Observation{.ext_id = "incorrect", .entity_id = 1, .ts_ms = d.start});
    for (int day = 4; day < 7; ++day) {
        const auto start = d.start + day * 86400000LL + 8 * 3600000LL;
        const auto index = d.observations.size();
        Observation o;
        o.entity_id = 1;
        o.ext_id = "tracked";
        o.source_id = 1;
        o.ts_ms = start + 60000;
        o.lat = point.lat;
        o.lon = point.lon;
        o.edge_candidates = {edge};
        d.observations.push_back(o);
        d.by_edge[edge].push_back(index);
        d.by_entity[1].push_back(index);
        for (int agent = 1; agent <= day - 3; ++agent)
            d.truth.push_back({static_cast<uint64_t>(agent), edge, start, start + 120000});
    }

    const auto result = evaluate(d, graph);
    EXPECT_EQ(result["split"], "Тестовые сутки 5–7");
    EXPECT_EQ(result["test_from"], "2026-10-16T21:00:00Z");
    EXPECT_EQ(result["test_to"], "2026-10-19T21:00:00Z");
    EXPECT_EQ(result["route_samples"], 3);
    EXPECT_EQ(result["metrics"]["route_edge_recall"], 1.0);
    EXPECT_EQ(result["metrics"]["identity_precision"], 1.0);
    EXPECT_EQ(result["flow_samples"], 3);
    ASSERT_EQ(result["samples"].size(), 9);
    double expected_mape = 0;
    for (size_t day = 0; day < 3; ++day) {
        const auto &sample = result["samples"][3 * day];
        EXPECT_EQ(sample["truth"], day + 1);
        const auto from = d.start + (day + 4) * 86400000LL + 8 * 3600000LL;
        EXPECT_EQ(sample["from"], iso_time(from));
        EXPECT_EQ(sample["to"], iso_time(from + 3600000));
        expected_mape += std::abs(sample["estimate"].get<double>() - (day + 1)) / (day + 1);
        EXPECT_TRUE(result["samples"][3 * day + 1]["error"].is_null());
    }
    EXPECT_DOUBLE_EQ(result["metrics"]["flow_mape"].get<double>(), expected_mape / 3);
    ASSERT_EQ(result["unavailable_areas"].size(), 2);
    EXPECT_EQ(result["unavailable_areas"][0]["area"], "m4");
    EXPECT_FALSE(result["unavailable_areas"][0]["reason"].get<std::string>().empty());
}
TEST_F(NetworkTest, QualityUsesAllShortRunDaysAndExcludesTheWindowEnd) {
    Dataset d;
    d.config.days = 2;
    d.start = parse_time("2026-10-13");
    d.end = d.start + 2 * 86400000LL;
    const auto edge = graph.resolve({{"area", "kashira"}}).front();
    const auto from = d.start + 86400000LL + 8 * 3600000LL;
    const auto to = from + 3600000;
    d.truth = {{1, edge, from - 1000, from},
               {2, edge, from - 1000, from + 1000},
               {3, edge, to, to + 1000}};
    const auto result = evaluate(d, graph);
    ASSERT_EQ(result["samples"].size(), 6);
    EXPECT_EQ(result["samples"][0]["truth"], 0);
    EXPECT_EQ(result["samples"][3]["truth"], 1);
    EXPECT_EQ(result["flow_samples"], 1);
}
TEST_F(NetworkTest, InferenceDoesNotReadTruth) {
    MappingEngine m(std::string(TRASSA_SOURCE_DIR) + "/config/mappings.json", "test");
    SimConfig c;
    c.agents = 50;
    c.days = 1;
    c.cameras = 5;
    auto d = simulate(graph, m, c, "test", [](auto, auto) {});
    auto query = Json{{"segment", {{"area", "all"}}}};
    auto first = count_flow(*d, graph, query);
    d->truth.clear();
    auto second = count_flow(*d, graph, query);
    EXPECT_EQ(first["people"], second["people"]);
    auto route = reconstruct(*d, graph, 100001, d->start, d->end);
    EXPECT_TRUE(route.contains("geojson"));
}
TEST_F(NetworkTest, SpatialPolygonResolvesRoads) {
    auto ids = graph.resolve({{"geometry",
                               {{"type", "Polygon"},
                                {"coordinates", Json::array({Json::array({{37.689, 55.599},
                                                                          {37.701, 55.599},
                                                                          {37.701, 55.609},
                                                                          {37.689, 55.609},
                                                                          {37.689, 55.599}})})}}}});
    EXPECT_GT(ids.size(), 0);
}

TEST(Identity, UnionFindRequiresConfidentLinks) {
    UnionFind links;
    links.link(1, 2, .7);
    EXPECT_NE(links.find(1), links.find(2));
    links.link(1, 2, .9);
    links.link(2, 3, .95);
    EXPECT_EQ(links.find(1), links.find(3));
}

TEST(Time, CalendarAndMilliseconds) {
    EXPECT_THROW(parse_time("2026-02-31T01:00:00Z"), std::invalid_argument);
    EXPECT_THROW(parse_time("2026-10-13T01:00:00+15:00"), std::invalid_argument);
    EXPECT_EQ(parse_time("2026-10-13T00:00:00.123Z") - parse_time("2026-10-13T00:00:00Z"), 123);
}
TEST_F(NetworkTest, TripsNeverOverlapInTime) {
    MappingEngine m(std::string(TRASSA_SOURCE_DIR) + "/config/mappings.json", "test");
    SimConfig c;
    c.agents = 50;
    c.days = 2;
    c.cameras = 5;
    auto d = simulate(graph, m, c, "test", [](auto, auto) {});
    std::map<uint64_t, int64_t> last;
    for (const auto &t : d->truth) {
        EXPECT_GE(t.enter, last[t.agent]);
        last[t.agent] = t.exit;
    }
}

TEST(Config, TransferBoundsAndDisabledDetectionRoundTrip) {
    for (int limit : {0, 2, 6}) {
        auto config = parse_config({{"max_transfers", limit}, {"detection", 0.}});
        EXPECT_EQ(config_json(config)["max_transfers"], limit);
        EXPECT_EQ(config.detection, 0.);
    }
    for (const auto &bad : Json::array({-1, 7, .5, "2", nullptr}))
        EXPECT_THROW(parse_config({{"max_transfers", bad}}), std::invalid_argument);
}

TEST_F(NetworkTest, ASourceHasIndependentErrorDetectionAndIdentificationConfidence) {
    MappingEngine mapping(std::string(TRASSA_SOURCE_DIR) + "/config/mappings.json", "seed");
    std::mt19937_64 rng(7);
    auto camera = place_observers(graph, 1, rng, .15).front();
    camera.error_rate = .03;
    const Json raw{{"plate", "SYN-123"}, {"ts_local", "2026-10-13 12:00:00"}};
    const auto low = mapping.apply(raw, camera, "a");
    camera.p_detect = .99;
    const auto high = mapping.apply(raw, camera, "b");
    EXPECT_NE(low.p_detect, high.p_detect);
    EXPECT_EQ(high.accuracy_m, low.accuracy_m);
    EXPECT_EQ(high.confidence, low.confidence);
    EXPECT_NEAR(high.confidence, .97, .001);
    camera.sigma_m = 120;
    const auto imprecise = mapping.apply(raw, camera, "c");
    EXPECT_EQ(high.p_detect, imprecise.p_detect);
    EXPECT_NE(high.accuracy_m, imprecise.accuracy_m);
    EXPECT_EQ(observation_json(imprecise)["p_detect"], .99);
}

TEST_F(NetworkTest, AZoneIsNotAnAnchorAndOnePassIsCountedOnlyOnce) {
    auto points = Json::array({{{"lat", 55.6},
                                {"lon", 37.6907},
                                {"at", "2026-10-13T10:00:00+03:00"},
                                {"confidence", 1},
                                {"accuracy_m", 5}},
                               {{"lat", 55.6},
                                {"lon", 37.6915},
                                {"at", "2026-10-13T10:01:00+03:00"},
                                {"confidence", 1},
                                {"accuracy_m", 5}},
                               {{"lat", 55.6},
                                {"lon", 37.6923},
                                {"at", "2026-10-13T10:02:00+03:00"},
                                {"confidence", 1},
                                {"accuracy_m", 5}}});
    const auto base = reconstruct_evidence(graph, points, "car");
    ASSERT_FALSE(base.contains("error"));
    auto &zone = points.emplace_back(Json{{"detected", false},
                                          {"source", "camera"},
                                          {"p_detect", .9},
                                          {"radius_m", 10},
                                          {"lat", 55.6},
                                          {"lon", 37.6915},
                                          {"at", "2026-10-13T10:00:00+03:00"},
                                          {"until", "2026-10-13T10:02:00+03:00"}});
    auto penalized = reconstruct_evidence(graph, points, "car");
    ASSERT_FALSE(penalized.contains("error"));
    EXPECT_EQ(penalized["anchors"].size(), 3);
    EXPECT_NEAR(penalized["miss_loss"].get<double>(), -std::log(.1), 1e-6);
    EXPECT_NEAR(penalized["score"].get<double>() - base["score"].get<double>(), -std::log(.1),
                1e-6);
    EXPECT_EQ(reconstruct_evidence(graph, points, "walk")["miss_loss"], 0);
    zone["p_detect"] = 0;
    EXPECT_EQ(reconstruct_evidence(graph, points, "car"), base);
    zone["p_detect"] = 1;
    zone["lat"] = 55.65;
    EXPECT_EQ(reconstruct_evidence(graph, points, "car"), base);
    zone["lat"] = 55.6;
    zone["at"] = "2026-10-13T09:00:00+03:00";
    zone["until"] = "2026-10-13T10:00:00+03:00";
    EXPECT_EQ(reconstruct_evidence(graph, points, "car"), base);
    zone["until"] = zone["at"];
    EXPECT_THROW(reconstruct_evidence(graph, points, "car"), std::invalid_argument);
    zone.erase("p_detect");
    zone["until"] = "2026-10-13T10:00:00+03:00";
    EXPECT_THROW(reconstruct_evidence(graph, points, "car"), std::invalid_argument);
}

TEST(Coverage, ChecksTheTimeOfCrossingInsideAnEdgeAndUnknownDeparture) {
    Observer zone;
    zone.point = {55.6, 37.695};
    zone.radius_m = 5;
    zone.p_detect = .8;
    const std::vector<Point> line{{55.6, 37.690}, {55.6, 37.700}, {55.6, 37.710}};
    const std::vector<double> offsets{0, 80, 100};
    zone.active_from = 20000;
    zone.active_to = 30000;
    EXPECT_EQ(miss_loss(zone, line, 0, 100000, 100, offsets), 0);
    zone.active_from = 39000;
    zone.active_to = 41000;
    const auto full = miss_loss(zone, line, 0, 100000, 100, offsets);
    EXPECT_NEAR(full, -std::log(.2), 1e-6);
    const auto partial = miss_loss(zone, line, 0, 120000, 100, offsets);
    EXPECT_GT(partial, 0);
    EXPECT_LT(partial, full);
    zone.p_detect = 1;
    EXPECT_TRUE(std::isfinite(miss_loss(zone, line, 0, 100000, 100, offsets)));
}

TEST_F(NetworkTest, StrictWeightedAndShortestUseEachRoadSpeedAtAnyHour) {
    const auto start = parse_time("2026-10-13T06:59:55+03:00");
    auto points = Json::array({{{"lat", 55.6},
                                {"lon", 37.69},
                                {"at", "2026-10-13T06:59:55+03:00"},
                                {"confidence", 1},
                                {"accuracy_m", 5}},
                               {{"lat", 55.6},
                                {"lon", 37.696},
                                {"at", "2026-10-13T07:01:55+03:00"},
                                {"confidence", 1},
                                {"accuracy_m", 5}}});
    const auto ids = graph.path(0, 2);
    ASSERT_EQ(ids.size(), 2);
    graph.edges[ids[1]].speed = 30;
    const double expected =
        graph.edges[ids[0]].length * 3.6 / 50 + graph.edges[ids[1]].length * 3.6 / 30;
    for (int hours : {0, 1, 6, 11}) {
        const auto at = start + hours * 3600000;
        points[0]["at"] = iso_time(at);
        points[1]["at"] = iso_time(at + 120000);
        const auto summary = graph.route_json(ids, at);
        EXPECT_EQ(summary["properties"]["from_ms"], at);
        for (const auto &result : {summary.at("properties"), reconstruct_manual(graph, points),
                                   reconstruct_evidence(graph, points, "car")}) {
            ASSERT_FALSE(result.contains("error"));
            EXPECT_NEAR(result["duration_s"].get<double>(), expected, .001);
            EXPECT_EQ(result.at("traffic_model"), "base_speed");
        }
    }
}

TEST_F(NetworkTest, FlowBoundarySendsOnlyCountsAndMasksSmallHours) {
    Dataset d;
    d.start = parse_time("2026-10-13");
    d.end = d.start + 7200000;
    for (uint64_t id = 1; id <= 11; ++id) {
        const size_t index = d.observations.size();
        d.observations.push_back(Observation{.source_id = 1,
                                             .ext_id = "private",
                                             .entity_id = id,
                                             .ts_ms = d.start + (id == 11 ? 3600000 : 0),
                                             .edge_candidates = {0}});
        d.by_edge[0].push_back(index);
        d.by_entity[id].push_back(index);
    }
    int calls = 0;
    Analytics analytics;
    analytics.flow = [&](const Json &facts) {
        ++calls;
        EXPECT_EQ(facts.size(), 7);
        EXPECT_EQ(facts.at("observed"), 11);
        EXPECT_EQ(facts.at("hours"), Json::array({10, nullptr}));
        EXPECT_EQ(facts.dump().find("private"), std::string::npos);
        return estimate_flow(facts);
    };
    const Json all = {{"area", "all"}};
    const Json small = {{"area", "all"}, {"from", iso_time(d.start + 3600000)}};
    const auto rows =
        compare_flow(d, graph, {{"queries", Json::array({all, small})}}, analytics).at("results");
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(rows[0]["method"], "coverage");
    EXPECT_TRUE(rows[0]["by_hour"][1]["people"].is_null());
    EXPECT_TRUE(rows[1]["suppressed"]);
}

TEST(Quality, MissingDenominatorsAndZeroTruthAreNotPerfectScores) {
    const auto result = score_quality(
        {{"matched_m", 0},
         {"total_m", 0},
         {"correct", 0},
         {"linked", 0},
         {"position_errors_m", Json::array()},
         {"windows", Json::array({{{"truth", 0}, {"estimate", 1}, {"ci90", {0, 2}}}})}});
    for (const auto &metric : result.at("metrics"))
        EXPECT_TRUE(metric.is_null());
    EXPECT_EQ(result.at("flow_samples"), 0);
    EXPECT_TRUE(result["scores"][0]["error"].is_null());
    EXPECT_EQ(result["scores"][0]["covered"], true);
}

TEST(Analytics, NativeAndServiceContractsShareTheSameExamples) {
    std::ifstream input(std::string(TRASSA_SOURCE_DIR) + "/tests/analytics_cases.json");
    ASSERT_TRUE(input);
    const auto examples = Json::parse(input);
    for (const auto &example : examples.at("flow"))
        EXPECT_EQ(estimate_flow(example.at("input")), example.at("expected")) << example.at("name");
    for (const auto &example : examples.at("quality"))
        EXPECT_EQ(score_quality(example.at("input")), example.at("expected")) << example.at("name");
}
