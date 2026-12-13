#include "mapping.hpp"
#include <iomanip>
#include <sstream>
namespace trassa {
Json MappingEngine::native_record(const Agent &a, const Observer &s, int64_t t,
                                  std::mt19937_64 &rng) const {
    int k = s.type == "camera"    ? 0
            : s.type == "fuel"    ? 2
            : s.type == "airport" ? 3
            : s.type == "store"   ? 6
            : s.type == "cell"    ? 1
                                  : 5;
    std::string id = a.ids[k];
    if (s.type == "camera" && std::bernoulli_distribution(s.error_rate)(rng))
        id[2] = id[2] == '7' ? '1' : '7';
    const auto iso = iso_time(t);
    auto local = iso_time(t + 10800000);
    local = local.substr(0, 19);
    std::replace(local.begin(), local.end(), 'T', ' ');
    if (s.type == "camera")
        return {{"cam_code", s.code},
                {"plate", id},
                {"ts_local", local},
                {"direction", 1},
                {"speed_kmh", 40}};
    if (s.type == "fuel") {
        std::string dt = local.substr(8, 2) + "." + local.substr(5, 2) + "." + local.substr(0, 4) +
                         " " + local.substr(11);
        return {{"station_id", s.code}, {"card_hash", id}, {"dt", dt},
                {"fuel", "AI95"},       {"liters", 32.5},  {"amount", 2010.0}};
    }
    if (s.type == "airport")
        return {{"flight", "SU1" + std::to_string(a.entity % 900)},
                {"airport", "DME"},
                {"gate", "12"},
                {"boarding_time", iso},
                {"passengers",
                 Json::array({{{"doc_hash", id}, {"seat", "14C"}, {"status", "boarded"}}})}};
    if (s.type == "store" && std::bernoulli_distribution(.3)(rng))
        return {{"ap", s.code}, {"mac_hash", a.ids[4]}, {"rssi", -71}, {"ts", t / 1000}};
    if (s.type == "store")
        return {{"store", s.code},
                {"loyalty", id},
                {"ts", t / 1000},
                {"items", Json::array({{{"sku", "DEMO-123"}, {"qty", 2}}})}};
    if (s.type == "cell")
        return {{"imsi_hash", id}, {"cell_id", s.id}, {"event", "handover"}, {"ts_ms", t}};
    return {{"card_no_hash", id}, {"stop_code", s.code}, {"validation_time", local}};
}
Observation MappingEngine::apply(const Json &raw, const Observer &s,
                                 const std::string &native_id) const {
    const auto &rule = rules_.at(s.type);
    bool wifi = s.type == "store" && raw.contains("mac_hash");
    auto id = raw.at(Json::json_pointer(wifi ? "/mac_hash" : rule.at("id").get<std::string>()))
                  .get<std::string>();
    if (id.empty())
        throw std::invalid_argument("Пустой идентификатор");
    auto time = raw.at(Json::json_pointer(rule.at("time").get<std::string>()));
    std::string fmt = rule.at("time_format");
    int64_t t = 0;
    if (fmt == "milliseconds")
        t = time.get<int64_t>();
    else if (fmt == "seconds")
        t = time.get<int64_t>() * 1000;
    else {
        auto text = time.get<std::string>();
        if (fmt == "ru") {
            if (text.size() != 19)
                throw std::invalid_argument("Некорректная дата CSV");
            text = text.substr(6, 4) + "-" + text.substr(3, 2) + "-" + text.substr(0, 2) + "T" +
                   text.substr(11) + "+03:00";
        } else if (fmt == "moscow") {
            if (text.size() != 19)
                throw std::invalid_argument("Некорректная дата источника");
            text[10] = 'T';
            text += "+03:00";
        }
        t = parse_time(text);
    }
    Observation o;
    o.obs_id = stable_id(std::to_string(s.id) + ":" + native_id);
    o.source_id = s.type == "camera"    ? 1
                  : s.type == "fuel"    ? 2
                  : s.type == "airport" ? 3
                  : s.type == "store"   ? 4
                  : s.type == "cell"    ? 5
                                        : 6;
    o.device_id = s.id;
    o.ext_id_type = wifi ? IdType::MacHash : static_cast<IdType>(rule.at("id_type").get<int>());
    o.ext_id = pseudonym(id, key_);
    o.ts_ms = t - static_cast<int64_t>(s.skew_s * 1000);
    o.lat = s.point.lat;
    o.lon = s.point.lon;
    o.accuracy_m = s.sigma_m;
    o.geom_kind = s.type == "cell" ? GeomKind::Zone : GeomKind::Point;
    o.zone_id = s.type == "cell" ? s.id : 0;
    o.p_detect = s.p_detect;
    o.confidence = std::clamp(1. - s.error_rate, 0., 1.);
    o.meta = raw;
    return o;
}
void MappingEngine::enrich(Observation &o, const RoadGraph &g,
                           const std::unordered_map<std::string, uint64_t> &registry) const {
    if (auto it = registry.find(o.ext_id); it != registry.end())
        o.entity_id = it->second;
    else
        o.entity_id = 2000000000ULL + (stable_id(o.ext_id) % 1000000000ULL);
    o.h3_r9 = h3_cell({o.lat, o.lon}, 9);
    o.h3_r7 = h3_cell({o.lat, o.lon}, 7);
    if (o.source_id == 6 && o.meta.value("mode", "") == "metro") {
        if (o.meta.at("station").get<size_t>() >= g.metro.stations.size())
            throw std::invalid_argument("Неизвестная станция метро");
        return;
    }
    auto candidates = g.nearest_edges({o.lat, o.lon}, std::max(35.0, 3.0 * o.accuracy_m),
                                      o.geom_kind == GeomKind::Zone ? 6 : 4);
    for (auto [id, d] : candidates)
        o.edge_candidates.push_back(id);
    if (o.edge_candidates.empty())
        throw std::invalid_argument("Нет рёбер-кандидатов в зоне погрешности");
}
} // namespace trassa
