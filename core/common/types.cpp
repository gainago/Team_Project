#include "types.hpp"
#include <h3/h3api.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#define XXH_INLINE_ALL
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <sys/stat.h>
#include <xxhash.h>
namespace trassa {
int64_t parse_time(const std::string &s) {
    if (s.size() != 10 && s.size() < 19)
        throw std::invalid_argument("Дата должна быть ISO 8601");
    std::tm tm{};
    std::istringstream in(s.substr(0, 19));
    in >> std::get_time(&tm, s.size() == 10 ? "%Y-%m-%d" : "%Y-%m-%dT%H:%M:%S");
    if (in.fail())
        throw std::invalid_argument("Некорректная дата ISO 8601");
    auto original = tm;
    int offset = 0, milliseconds = 0;
    size_t pos = s.size() == 10 ? 10 : 19;
    if (pos < s.size() && s[pos] == '.') {
        ++pos;
        size_t digits = 0;
        while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) {
            if (digits >= 3)
                throw std::invalid_argument("Точность времени: до миллисекунд");
            milliseconds = milliseconds * 10 + s[pos++] - '0';
            ++digits;
        }
        if (digits == 0)
            throw std::invalid_argument("Некорректные миллисекунды");
        while (digits++ < 3)
            milliseconds *= 10;
    }
    if (pos < s.size()) {
        if (s[pos] == 'Z' && pos + 1 == s.size())
            ++pos;
        else if ((s[pos] == '+' || s[pos] == '-') && s.size() == pos + 6 && s[pos + 3] == ':') {
            int hour = std::stoi(s.substr(pos + 1, 2)), minute = std::stoi(s.substr(pos + 4, 2));
            if (hour > 14 || minute > 59 || (hour == 14 && minute != 0))
                throw std::invalid_argument("Некорректный часовой пояс");
            offset = (hour * 60 + minute) * 60;
            if (s[pos] == '-')
                offset = -offset;
            pos += 6;
        } else
            throw std::invalid_argument("Некорректный часовой пояс ISO 8601");
    }
    const auto sec = timegm(&tm);
    if (pos != s.size() || tm.tm_year != original.tm_year || tm.tm_mon != original.tm_mon ||
        tm.tm_mday != original.tm_mday || tm.tm_hour != original.tm_hour ||
        tm.tm_min != original.tm_min || tm.tm_sec != original.tm_sec)
        throw std::invalid_argument("Такой даты не существует");
    return (sec - offset) * 1000 + milliseconds;
}
std::string iso_time(int64_t ms) {
    time_t t = ms / 1000;
    std::tm tm{};
    gmtime_r(&t, &tm);
    char b[32];
    std::strftime(b, sizeof(b), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return b;
}
std::string pseudonym(const std::string &value, const std::string &key) {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()),
         reinterpret_cast<const unsigned char *>(value.data()), value.size(), digest, &len);
    std::ostringstream s;
    for (unsigned i = 0; i < len; ++i)
        s << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(digest[i]);
    return s.str();
}
uint64_t stable_id(const std::string &s) {
    return XXH3_64bits(s.data(), s.size());
}
uint64_t h3_cell(Point p, int res) {
    LatLng loc{p.lat * 3.141592653589793 / 180, p.lon * 3.141592653589793 / 180};
    H3Index index = 0;
    latLngToCell(&loc, res, &index);
    return index;
}
std::string read_secret(const std::string &runtime) {
    if (auto v = std::getenv("TRASSA_HMAC_KEY"); v && *v) {
        if (std::string(v).size() < 24)
            throw std::runtime_error("TRASSA_HMAC_KEY: минимум 24 символа");
        return v;
    }
    std::filesystem::create_directories(runtime);
    std::string path = runtime + "/hmac.key";
    std::ifstream input(path);
    std::string key;
    if (input >> key)
        return key;
    unsigned char random[32];
    if (RAND_bytes(random, sizeof(random)) != 1)
        throw std::runtime_error("RAND_bytes failed");
    std::ostringstream out;
    for (auto v : random)
        out << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(v);
    key = out.str();
    std::ofstream(path) << key;
    chmod(path.c_str(), 0600);
    return key;
}
Json observation_json(const Observation &o) {
    return {{"obs_id", o.obs_id},
            {"source_id", o.source_id},
            {"device_id", o.device_id},
            {"ext_id_type", static_cast<int>(o.ext_id_type)},
            {"ext_id", o.ext_id},
            {"entity_id", o.entity_id},
            {"ts_ms", o.ts_ms},
            {"lat", o.lat},
            {"lon", o.lon},
            {"accuracy_m", o.accuracy_m},
            {"geom_kind", static_cast<int>(o.geom_kind)},
            {"zone_id", o.zone_id},
            {"confidence", o.confidence},
            {"p_detect", o.p_detect},
            {"edge_candidates", o.edge_candidates},
            {"h3_r9", o.h3_r9},
            {"h3_r7", o.h3_r7},
            {"meta", o.meta}};
}
Json config_json(const SimConfig &c) {
    return {{"agents", c.agents},       {"days", c.days},
            {"cameras", c.cameras},     {"seed", c.seed},
            {"date", c.date},           {"noise", c.noise},
            {"car_share", c.car_share}, {"detection", c.detection},
            {"scenario", c.scenario},   {"max_transfers", c.max_transfers}};
}
SimConfig parse_config(const Json &j) {
    SimConfig c;
    c.agents = j.value("agents", c.agents);
    c.days = j.value("days", c.days);
    c.cameras = j.value("cameras", c.cameras);
    c.seed = j.value("seed", c.seed);
    c.date = j.value("date", c.date);
    c.noise = j.value("noise", c.noise);
    c.car_share = j.value("car_share", c.car_share);
    c.detection = j.value("detection", c.detection);
    c.scenario = j.value("scenario", c.scenario);
    if (j.contains("max_transfers") && (!j.at("max_transfers").is_number_integer() ||
                                        j.at("max_transfers") < 0 || j.at("max_transfers") > 6))
        throw std::invalid_argument("Число пересадок должно быть целым от 0 до 6");
    c.max_transfers = j.value("max_transfers", c.max_transfers);
    if (c.agents < 50 || c.agents > 50000 || c.days < 1 || c.days > 7 || c.cameras < 5 ||
        c.cameras > 200 || !std::isfinite(c.noise) || c.noise < 0 || c.noise > 3 ||
        !std::isfinite(c.car_share) || c.car_share < 0 || c.car_share > 1 ||
        !std::isfinite(c.detection) || c.detection < 0 || c.detection > 1)
        throw std::invalid_argument(
            "Проверьте параметры: 50–50 000 агентов, 1–7 суток, 5–200 камер");
    if (c.scenario != "weekday" && c.scenario != "weekend" && c.scenario != "airport" &&
        c.scenario != "rush")
        throw std::invalid_argument("Неизвестный сценарий");
    if (c.date.size() != 10)
        throw std::invalid_argument("Дата: ГГГГ-ММ-ДД");
    parse_time(c.date);
    return c;
}
} // namespace trassa
