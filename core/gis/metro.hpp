#pragma once
#include "common/types.hpp"
namespace trassa {
class RoadGraph;
struct MetroStation {
    std::string name;
    Point point;
    uint32_t node{};
};
struct MetroPath {
    std::vector<uint32_t> stations;
    std::vector<std::string> lines;
    std::vector<double> segment_s;
    uint32_t transfers{};
    double distance_m{}, duration_s{};
};
class MetroNetwork {
  public:
    std::vector<MetroStation> stations;
    void load(const RoadGraph &roads, const Json &data);
    MetroPath path(uint32_t from, uint32_t to) const;
    Json geojson() const;

  private:
    struct Line {
        std::string name;
        std::vector<uint32_t> stops;
    };
    std::vector<Line> lines_;
    std::vector<std::vector<MetroPath>> paths_;
};
} // namespace trassa
