#include "postgres_store.hpp"
#include <iostream>
#include <libpq-fe.h>
#include <sstream>

namespace trassa {
namespace {
using Connection = std::unique_ptr<PGconn, decltype(&PQfinish)>;
using Result = std::unique_ptr<PGresult, decltype(&PQclear)>;

[[noreturn]] void database_error(PGconn *db) {
    std::cerr << "PostgreSQL: " << PQerrorMessage(db) << '\n';
    throw std::runtime_error("Ошибка хранилища PostgreSQL");
}

Connection connect(const std::string &dsn) {
    const char *keys[]{"connect_timeout", "application_name", "dbname", nullptr};
    const char *values[]{"5", "trassa", dsn.c_str(), nullptr};
    Connection db(PQconnectdbParams(keys, values, 1), PQfinish);
    if (!db)
        throw std::runtime_error("Не удалось создать соединение с PostgreSQL");
    if (PQstatus(db.get()) != CONNECTION_OK || PQsetClientEncoding(db.get(), "UTF8") != 0)
        database_error(db.get());
    return db;
}

Result execute(PGconn *db, const char *sql, ExecStatusType expected,
               std::initializer_list<const char *> params = {}) {
    Result result(params.size() == 0 ? PQexec(db, sql)
                                     : PQexecParams(db, sql, static_cast<int>(params.size()), nullptr,
                                                    params.begin(), nullptr, nullptr, 0),
                  PQclear);
    if (!result || PQresultStatus(result.get()) != expected)
        database_error(db);
    return result;
}

std::string value(PGresult *rows, int column) {
    return {PQgetvalue(rows, 0, column), static_cast<size_t>(PQgetlength(rows, 0, column))};
}
} // namespace

PostgresStore::PostgresStore(std::string dsn) : dsn_(std::move(dsn)) {}

void PostgresStore::migrate(const std::string &filename) const {
    std::ifstream input(filename);
    if (!input)
        throw std::runtime_error("Не найдена миграция PostgreSQL: " + filename);
    std::ostringstream sql;
    sql << input.rdbuf();
    auto db = connect(dsn_);
    execute(db.get(), sql.str().c_str(), PGRES_COMMAND_OK);
}

std::optional<SimConfig> PostgresStore::latest_config() const {
    auto db = connect(dsn_);
    auto row = execute(db.get(), "SELECT config FROM staging.dataset_run ORDER BY run_id DESC LIMIT 1",
                       PGRES_TUPLES_OK);
    if (PQntuples(row.get()) == 0)
        return {};
    return parse_config(Json::parse(value(row.get(), 0)));
}

uint64_t PostgresStore::save(const Dataset &dataset) const {
    std::array<ExportFile, 6> files;
    for (uint32_t source = 1; source <= files.size(); ++source)
        files[source - 1] = export_native(dataset, source);
    auto db = connect(dsn_);
    execute(db.get(), "BEGIN", PGRES_COMMAND_OK);
    const auto config = config_json(dataset.config).dump();
    const auto count = std::to_string(dataset.observations.size());
    auto run = execute(db.get(),
                       "INSERT INTO staging.dataset_run (fingerprint, config, observation_count)"
                       " VALUES ($1, $2::jsonb, $3::bigint) RETURNING run_id",
                       PGRES_TUPLES_OK, {dataset.fingerprint.c_str(), config.c_str(), count.c_str()});
    const auto run_id = value(run.get(), 0);
    for (size_t i = 0; i < files.size(); ++i) {
        const auto source = std::to_string(i + 1);
        const auto &file = files[i];
        execute(db.get(),
                "INSERT INTO staging.native_export (run_id, source_id, filename, mime, body)"
                " VALUES ($1::bigint, $2::smallint, $3, $4, $5)",
                PGRES_COMMAND_OK, {run_id.c_str(), source.c_str(), file.filename.c_str(),
                                   file.mime.c_str(), file.body.c_str()});
    }

    constexpr size_t batch_size = 512;
    for (size_t begin = 0; begin < dataset.observations.size(); begin += batch_size) {
        Json batch = Json::array();
        const auto end = std::min(begin + batch_size, dataset.observations.size());
        for (size_t i = begin; i < end; ++i)
            batch.push_back(observation_json(dataset.observations[i]));
        const auto rows = batch.dump();
        execute(db.get(),
                "INSERT INTO staging.normalized_observation (run_id, obs_id, source_id, ts_ms, payload)"
                " SELECT $1::bigint, (doc->>'obs_id')::numeric(20,0), (doc->>'source_id')::smallint,"
                " (doc->>'ts_ms')::bigint, doc FROM jsonb_array_elements($2::jsonb) AS docs(doc)",
                PGRES_COMMAND_OK, {run_id.c_str(), rows.c_str()});
    }
    execute(db.get(), "COMMIT", PGRES_COMMAND_OK);
    return std::stoull(run_id);
}

ExportFile PostgresStore::native_export(uint64_t run_id, uint32_t source) const {
    const auto run_text = std::to_string(run_id), source_text = std::to_string(source);
    auto db = connect(dsn_);
    auto rows = execute(db.get(),
                        "SELECT filename, mime, body FROM staging.native_export"
                        " WHERE run_id = $1::bigint AND source_id = $2::smallint",
                        PGRES_TUPLES_OK, {run_text.c_str(), source_text.c_str()});
    if (PQntuples(rows.get()) != 1)
        throw std::runtime_error("В PostgreSQL отсутствует выгрузка этого источника");
    return {value(rows.get(), 0), value(rows.get(), 1), value(rows.get(), 2)};
}
} // namespace trassa
