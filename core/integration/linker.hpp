#pragma once
#include "common/types.hpp"
namespace trassa {
// Inferred links use observations only. A single crowded co-occurrence cannot merge identities.
size_t infer_identity_links(Dataset &dataset, double threshold = 0.80);
class UnionFind {
  public:
    uint64_t find(uint64_t id) {
        auto [it, inserted] = parent_.try_emplace(id, id);
        if (it->second != id)
            it->second = find(it->second);
        return it->second;
    }
    void link(uint64_t a, uint64_t b, double weight, double threshold = .8) {
        if (weight < threshold)
            return;
        a = find(a);
        b = find(b);
        if (a != b)
            parent_[std::max(a, b)] = std::min(a, b);
    }

  private:
    std::map<uint64_t, uint64_t> parent_;
};
} // namespace trassa
