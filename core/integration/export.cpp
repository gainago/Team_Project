#include "export.hpp"
#include <sstream>
namespace trassa {
namespace {
std::string field(const Json &row, const std::string &key) {
    const auto &v = row.at(key);
    return v.is_string() ? v.get<std::string>() : v.dump();
}
std::string quote_csv(std::string value, char delimiter) {
    if (value.find_first_of(std::string(1, delimiter) + "\"\r\n") == std::string::npos)
        return value;
    std::string out = "\"";
    for (char c : value) {
        out += c;
        if (c == '"')
            out += '"';
    }
    return out + '"';
}
} // namespace
ExportFile export_native(const Dataset &d, uint32_t source) {
    if (source < 1 || source > 6)
        throw std::invalid_argument("Источник должен быть от 1 до 6");
    std::array<std::string, 6> names{"camera.sql",  "fuel.csv",   "airport.jsonl",
                                     "store.jsonl", "cell.jsonl", "transit.csv"};
    ExportFile file{names[source - 1],
                    source == 1                  ? "application/sql"
                    : source == 2 || source == 6 ? "text/csv; charset=utf-8"
                                                 : "application/x-ndjson; charset=utf-8",
                    {}};
    std::ostringstream out;
    if (source == 1)
        out << "-- Synthetic vendor camera data. Idempotent replay by pass_id.\n";
    if (source == 2)
        out << "station_id;card_hash;dt;fuel;liters;amount\n";
    if (source == 6)
        out << "card_no_hash,stop_code,validation_time,mode,validation,station\n";
    for (const auto &o : d.observations) {
        if (o.source_id != source)
            continue;
        const auto &r = o.meta;
        if (source == 1) {
            auto sql = [](std::string s) {
                std::string out = "'";
                for (char c : s) {
                    out += c;
                    if (c == '\'')
                        out += '\'';
                }
                return out + "'";
            };
            out << "INSERT INTO passes(pass_id,cam_code,plate,ts_local,direction,speed_kmh) VALUES "
                   "("
                << (o.obs_id & 0x7fffffffffffffffULL) << "," << sql(field(r, "cam_code")) << ","
                << sql(field(r, "plate")) << "," << sql(field(r, "ts_local")) << ","
                << field(r, "direction") << "," << field(r, "speed_kmh")
                << ") ON CONFLICT(pass_id) DO NOTHING;\n";
        } else if (source == 2 || source == 6) {
            const auto keys =
                source == 2
                    ? std::vector<std::string>{"station_id", "card_hash", "dt",
                                               "fuel",       "liters",    "amount"}
                    : std::vector<std::string>{"card_no_hash", "stop_code", "validation_time"};
            char delimiter = source == 2 ? ';' : ',';
            for (size_t i = 0; i < keys.size(); ++i) {
                if (i)
                    out << delimiter;
                out << quote_csv(field(r, keys[i]), delimiter);
            }
            if (source == 6)
                for (const auto &key : {"mode", "validation", "station"})
                    out << delimiter
                        << (r.contains(key) ? quote_csv(field(r, key), delimiter) : "");
            out << '\n';
        } else
            out << r.dump() << '\n';
    }
    file.body = out.str();
    return file;
}
} // namespace trassa
