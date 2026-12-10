#pragma once
#include "gis/graph.hpp"
#include "integration/mapping.hpp"
#include <functional>
#include <stop_token>
namespace trassa {
using Progress = std::function<void(double, const std::string &)>;
std::vector<Observer> place_observers(const RoadGraph &g, uint32_t cameras, std::mt19937_64 &rng,
                                      double detection);
std::shared_ptr<Dataset> simulate(const RoadGraph &g, const MappingEngine &mapping,
                                  const SimConfig &config, const std::string &key,
                                  Progress progress, std::stop_token stop = {});
void save_dataset(const Dataset &d, const std::string &directory);
} // namespace trassa
