#pragma once
#include "common/types.hpp"
#include "metro.hpp"
#include <boost/geometry.hpp>
#include <boost/geometry/index/rtree.hpp>
#include <boost/graph/adjacency_list.hpp>
#include <mutex>
namespace trassa {
struct Node {
    uint64_t id{};
    Point point;
    uint16_t partition{};
};
struct Edge {
    uint64_t id{};
    uint32_t src{}, dst{};
    double length{}, speed{};
    std::string name, road_class;
    std::vector<Point> geometry;
    bool bidirectional{}, reversed{};
};
struct EdgePosition {
    uint64_t edge{};
    size_t segment{};
    double offset_m{};
    Point point;
};
inline bool walkable(const Edge &e) {
    return e.road_class != "motorway" && e.road_class != "motorway_link" &&
           e.road_class != "trunk" && e.road_class != "trunk_link";
}
inline bool driveable(const Edge &e) {
    return e.road_class != "footway" && e.road_class != "steps" && e.road_class != "path" &&
           e.road_class != "pedestrian" && e.road_class != "cycleway" &&
           e.road_class != "bridleway";
}
struct Weight {
    double seconds{};
    uint64_t edge{};
};
using BGraph =
    boost::adjacency_list<boost::vecS, boost::vecS, boost::directedS, boost::no_property, Weight>;
using GPoint = boost::geometry::model::point<double, 2, boost::geometry::cs::cartesian>;
using Box = boost::geometry::model::box<GPoint>;
class RoadGraph {
  public:
    void load(const std::string &file);
    Json places = Json::object();
    MetroNetwork metro;
    std::vector<Node> nodes;
    std::vector<Edge> edges;
    BGraph graph;
    uint32_t nearest_node(Point p) const;
    std::vector<std::pair<uint64_t, double>> nearest_edges(Point p, double radius,
                                                           size_t limit = 5) const;
    std::vector<uint64_t> path(uint32_t from, uint32_t to) const;
    std::vector<uint64_t> alternative_path(uint32_t from, uint32_t to) const;
    std::vector<uint64_t> reachable(uint32_t from, double seconds) const;
    Json geojson(const std::vector<uint64_t> &ids = {}, bool unique = true) const;
    Json route_json(const std::vector<uint64_t> &ids, int64_t at_ms = 0) const;
    std::vector<uint64_t> resolve(const Json &segment) const;
    double path_length(const std::vector<uint64_t> &ids) const;
    double distance_to_edge(Point p, uint64_t id) const;
    EdgePosition position_on_edge(Point p, uint64_t id) const;

  private:
    boost::geometry::index::rtree<std::pair<Box, uint64_t>, boost::geometry::index::quadratic<16>>
        index_;
    mutable std::mutex cache_mutex_;
    mutable std::unordered_map<uint64_t, std::vector<uint64_t>> cache_;
    mutable std::unordered_map<uint32_t, std::shared_ptr<std::vector<uint32_t>>> trees_;
};
} // namespace trassa
