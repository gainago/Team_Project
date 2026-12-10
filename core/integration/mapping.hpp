#pragma once
#include "common/types.hpp"
#include "gis/graph.hpp"
namespace trassa {
class MappingEngine {
  public:
    MappingEngine(const std::string &path, std::string key) : key_(std::move(key)) {
        std::ifstream f(path);
        f >> rules_;
    }
    Observation apply(const Json &raw, const Observer &source, const std::string &native_id) const;
    void enrich(Observation &o, const RoadGraph &g,
                const std::unordered_map<std::string, uint64_t> &registry) const;
    Json native_record(const Agent &a, const Observer &s, int64_t t, std::mt19937_64 &rng) const;

  private:
    Json rules_;
    std::string key_;
};
} // namespace trassa
