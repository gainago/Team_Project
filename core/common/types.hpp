#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
namespace trassa {
using Json = nlohmann::json;
enum class IdType : uint8_t { Plate, PhoneHash, CardHash, DocHash, MacHash, TransitCard, Loyalty };
enum class GeomKind : uint8_t { Point, Zone };
struct Point {
    double lat{}, lon{};
};
struct Observation {
    uint64_t obs_id{};
    uint32_t source_id{}, device_id{};
    IdType ext_id_type{};
    std::string ext_id;
    uint64_t entity_id{};
    int64_t ts_ms{};
    double lat{}, lon{};
    float accuracy_m{};
    GeomKind geom_kind{};
    uint32_t zone_id{};
    float confidence{};
    std::vector<uint64_t> edge_candidates;
    uint64_t h3_r9{}, h3_r7{};
    Json meta = Json::object();
};
struct Observer {
    uint32_t id{};
    std::string code, name, type, format, owner;
    Point point;
    uint64_t edge{};
    double p_detect{}, sigma_m{}, sigma_t{}, skew_s{}, error_rate{}, radius_m{};
    bool enabled = true;
};
struct Agent {
    uint64_t entity{};
    std::string kind, mode;
    uint32_t home{}, work{};
    std::array<std::string, 7> ids;
};
struct Trace {
    uint64_t agent{}, edge{};
    int64_t enter{}, exit{};
};
struct SimConfig {
    uint32_t agents = 1200, days = 7, cameras = 50, seed = 42;
    std::string date = "2026-10-13", scenario = "weekday";
    double noise = 1.0, car_share = 0.62, detection = 0.90;
};
struct Dataset {
    SimConfig config;
    int64_t start{}, end{};
    double duration_s{};
    std::vector<Agent> agents;
    std::vector<Observer> observers;
    std::vector<Observation> observations;
    // Truth is accessed only by simulator/evaluator, never by route or count.
    std::vector<Trace> truth;
    std::unordered_map<std::string, uint64_t> truth_identity;
    std::unordered_map<uint64_t, std::vector<size_t>> by_entity, by_edge;
    std::unordered_map<std::string, uint64_t> identity;
    std::vector<Json> rejected;
    std::array<uint64_t, 6> source_counts{};
    std::array<uint64_t, 4> activity_counts{};
    std::string fingerprint;
    uint64_t storage_run_id{};
};
inline double meters(Point a, Point b) {
    constexpr double rad = 3.141592653589793 / 180.0;
    const double x = (b.lon - a.lon) * rad * std::cos((a.lat + b.lat) * rad / 2),
                 y = (b.lat - a.lat) * rad;
    return 6371000.0 * std::hypot(x, y);
}
int64_t parse_time(const std::string &s);
std::string iso_time(int64_t ms);
std::string pseudonym(const std::string &value, const std::string &key);
uint64_t stable_id(const std::string &value);
uint64_t h3_cell(Point p, int resolution);
Json observation_json(const Observation &o);
Json config_json(const SimConfig &c);
SimConfig parse_config(const Json &j);
std::string read_secret(const std::string &runtime);
inline Json feature_collection(Json features) {
    return {{"type", "FeatureCollection"}, {"features", std::move(features)}};
}
inline Json coordinate(Point p) {
    return Json::array({p.lon, p.lat});
}
} // namespace trassa
