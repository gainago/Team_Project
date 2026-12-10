#include "linker.hpp"
namespace trassa {
size_t infer_identity_links(Dataset &d, double threshold) {
    struct Candidate {
        size_t hits{};
        std::set<int64_t> days;
    };
    std::unordered_map<uint64_t, std::vector<size_t>> known;
    for (size_t i = 0; i < d.observations.size(); ++i) {
        const auto &o = d.observations[i];
        if (o.source_id == 5 && o.entity_id < 2000000000ULL) {
            auto bucket = o.ts_ms / 60000;
            known[stable_id(std::to_string(o.h3_r9) + ":" + std::to_string(bucket))].push_back(i);
        }
    }
    std::map<std::string, std::map<uint64_t, Candidate>> candidates;
    for (const auto &o : d.observations) {
        if (o.entity_id < 2000000000ULL)
            continue;
        const auto bucket = o.ts_ms / 60000;
        for (int shift = -1; shift <= 1; ++shift) {
            auto key = stable_id(std::to_string(o.h3_r9) + ":" + std::to_string(bucket + shift));
            auto it = known.find(key);
            if (it == known.end())
                continue;
            for (auto idx : it->second) {
                const auto &other = d.observations[idx];
                if (std::abs(o.ts_ms - other.ts_ms) > 30000 ||
                    meters({o.lat, o.lon}, {other.lat, other.lon}) > 180)
                    continue;
                auto &candidate = candidates[o.ext_id][other.entity_id];
                candidate.hits++;
                candidate.days.insert(o.ts_ms / 86400000);
            }
        }
    }
    size_t count = 0;
    for (const auto &[alias, choices] : candidates) {
        uint64_t best = 0;
        size_t score = 0, second = 0;
        const Candidate *winner = nullptr;
        for (const auto &[entity, candidate] : choices) {
            if (candidate.hits > score) {
                second = score;
                score = candidate.hits;
                best = entity;
                winner = &candidate;
            } else
                second = std::max(second, candidate.hits);
        }
        if (!winner)
            continue;
        double weight = 1 - std::exp(-static_cast<double>(winner->days.size()) / 3.0);
        if (weight < threshold || score < 4 * second)
            continue;
        d.identity[alias] = best;
        ++count;
    }
    for (auto &o : d.observations)
        if (auto it = d.identity.find(o.ext_id); it != d.identity.end())
            o.entity_id = it->second;
    return count;
}
} // namespace trassa
