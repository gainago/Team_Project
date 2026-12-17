#include "analytics_client.hpp"
#include "common/types.hpp"
#include "flow.hpp"
#include "gis/graph.hpp"
#include "integration/export.hpp"
#include "postgres_store.hpp"
#include "route.hpp"
#include "sim/simulator.hpp"
#include <atomic>
#include <drogon/drogon.h>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <thread>
namespace trassa {
using Request = drogon::HttpRequestPtr;
using Response = drogon::HttpResponsePtr;
struct Session {
    std::string role, user, csrf;
    int64_t expires;
};
struct Server {
    AnalyticsClient services;
    Analytics analytics = services.callbacks();
    RoadGraph graph;
    std::unique_ptr<MappingEngine> mapping;
    std::unique_ptr<PostgresStore> postgres;
    std::string root, runtime, key;
    std::atomic<std::shared_ptr<const Dataset>> dataset;
    std::mutex job_mutex, session_mutex, audit_mutex, quality_mutex;
    Json job = {{"running", false}, {"progress", 0}, {"stage", "Подготовка"}, {"error", nullptr}};
    std::unordered_map<std::string, Session> sessions;
    Json audit = Json::array(), quality_cache;
    bool demo = true;
    std::jthread worker;
    const char *storage_mode() const {
        return postgres ? "postgresql" : "local";
    }
    int64_t now() const {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch())
            .count();
    }
    void log(const Session &s, const std::string &action, uint64_t entity,
             const std::string &reason) {
        std::lock_guard lock(audit_mutex);
        Json row = {{"ts", iso_time(now())}, {"user", s.user},      {"role", s.role},
                    {"action", action},      {"entity_id", entity}, {"reason", reason}};
        audit.push_back(row);
        std::ofstream(runtime + "/audit.jsonl", std::ios::app) << row.dump() << '\n';
    }
    Response json(const Json &j, int status = 200) {
        auto r = drogon::HttpResponse::newHttpResponse();
        r->setStatusCode(static_cast<drogon::HttpStatusCode>(status));
        r->setContentTypeCode(drogon::CT_APPLICATION_JSON);
        r->setBody(j.dump());
        r->addHeader("Cache-Control", "no-store");
        return r;
    }
    Response fail(const std::string &message, int status) {
        return json({{"error", message}}, status);
    }
    std::optional<Session> session(const Request &req) {
        auto token = req->getCookie("trassa_session");
        std::lock_guard lock(session_mutex);
        auto it = sessions.find(token);
        if (it == sessions.end() || it->second.expires < now())
            return {};
        return it->second;
    }
    Response login(const Json &body) {
        auto role = body.value("role", std::string("analyst"));
        if (role != "analyst" && role != "operator" && role != "manager")
            return fail("Неизвестная роль", 400);
        if (!demo) {
            std::string variable = "TRASSA_" +
                                   (role == "operator"  ? std::string("OPERATOR")
                                    : role == "manager" ? std::string("MANAGER")
                                                        : std::string("ANALYST")) +
                                   "_PASSWORD";
            auto expected = std::getenv(variable.c_str());
            if (!expected || body.value("password", std::string()) != expected)
                return fail("Неверный пароль", 401);
        }
        std::random_device random;
        auto token = pseudonym(std::to_string(now()) + ":" + std::to_string(random()), key);
        Session s{role, "demo-" + role, pseudonym(token, key).substr(0, 32), now() + 8LL * 3600000};
        {
            std::lock_guard lock(session_mutex);
            sessions[token] = s;
        }
        auto r = json({{"role", role}, {"user", s.user}, {"csrf", s.csrf}, {"demo", demo}});
        drogon::Cookie cookie("trassa_session", token);
        cookie.setHttpOnly(true);
        cookie.setSameSite(drogon::Cookie::SameSite::kStrict);
        cookie.setPath("/");
        r->addCookie(cookie);
        return r;
    }
    void start_job(const SimConfig &config) {
        std::lock_guard lock(job_mutex);
        if (job["running"].get<bool>())
            throw std::runtime_error("Генерация уже выполняется");
        if (worker.joinable())
            worker.join();
        job = {{"running", true}, {"progress", 0}, {"stage", "Запуск модели"}, {"error", nullptr}};
        worker = std::jthread([this, config](std::stop_token stop) {
            try {
                auto result = simulate(
                    graph, *mapping, config, key,
                    [this](double value, const std::string &stage) {
                        std::lock_guard guard(job_mutex);
                        job["progress"] = value;
                        job["stage"] = stage;
                    },
                    stop);
                if (stop.stop_requested())
                    throw std::runtime_error("Генерация отменена");
                if (postgres)
                    result->storage_run_id = postgres->save(*result);
                else
                    save_dataset(*result, runtime);
                dataset.store(result);
                std::lock_guard guard(job_mutex);
                job = {{"running", false},
                       {"progress", 1},
                       {"stage", "Модель готова"},
                       {"error", nullptr},
                       {"fingerprint", result->fingerprint}};
            } catch (const std::exception &e) {
                std::lock_guard guard(job_mutex);
                job["running"] = false;
                job["error"] = e.what();
                job["stage"] = stop.stop_requested() ? "Отменено" : "Ошибка генерации";
            }
        });
    }
    Json summary(const Dataset &d) {
        Json counts = Json::array();
        for (int i = 0; i < 6; ++i)
            counts.push_back({{"source_id", i + 1}, {"count", d.source_counts[i]}});
        Json sample = Json::array();
        for (size_t i = 0; i < std::min<size_t>(8, d.agents.size()); ++i)
            sample.push_back({{"entity_id", d.agents[i].entity},
                              {"plate", d.agents[i].ids[0]},
                              {"kind", d.agents[i].kind}});
        return {{"ready", true},
                {"config", config_json(d.config)},
                {"from", iso_time(d.start)},
                {"to", iso_time(d.end)},
                {"agents", d.agents.size()},
                {"entities", d.by_entity.size()},
                {"observations", d.observations.size()},
                {"observers", d.observers.size()},
                {"graph_nodes", graph.nodes.size()},
                {"graph_edges", graph.edges.size()},
                {"source_counts", counts},
                {"activity_counts", d.activity_counts},
                {"rejected", d.rejected.size()},
                {"generation_s", d.duration_s},
                {"fingerprint", d.fingerprint},
                {"storage_mode", storage_mode()},
                {"storage_run_id", postgres ? Json(d.storage_run_id) : Json(nullptr)},
                {"demo", demo}};
    }
    Response handle(const Request &req) {
        const auto path = req->path();
        auto method = req->method();
        Json body = Json::object();
        if (method == drogon::Post && !req->body().empty())
            body = Json::parse(req->body());
        if (path == "/api/v1/health")
            return json({{"status", "ok"},
                         {"ready", bool(dataset.load())},
                         {"storage_mode", storage_mode()}});
        if (path == "/api/v1/session") {
            if (auto s = session(req))
                return json(
                    {{"role", s->role}, {"user", s->user}, {"csrf", s->csrf}, {"demo", demo}});
            if (demo)
                return login({{"role", "analyst"}});
            return fail("Требуется вход", 401);
        }
        if (path == "/api/v1/login" && method == drogon::Post)
            return login(body);
        auto auth = session(req);
        if (!auth)
            return fail("Сессия истекла. Войдите снова.", 401);
        auto s = *auth;
        if (method == drogon::Post && req->getHeader("X-CSRF-Token") != s.csrf)
            return fail("Некорректный токен сессии", 403);
        if (path == "/api/v1/logout") {
            std::lock_guard lock(session_mutex);
            sessions.erase(req->getCookie("trassa_session"));
            return json({{"ok", true}});
        }
        if (path == "/api/v1/simulation/status") {
            std::lock_guard lock(job_mutex);
            return json(job);
        }
        if (path == "/api/v1/simulation/start" && method == drogon::Post) {
            if (s.role != "manager")
                return fail("Запуск модели доступен руководителю", 403);
            auto config = parse_config(body);
            start_job(config);
            log(s, "simulation.start", 0, "seed=" + std::to_string(config.seed));
            return json({{"accepted", true}}, 202);
        }
        if (path == "/api/v1/simulation/cancel" && method == drogon::Post) {
            if (s.role != "manager")
                return fail("Недостаточно прав", 403);
            {
                std::lock_guard lock(job_mutex);
                if (!job["running"].get<bool>())
                    return json({{"accepted", false}});
                if (job["progress"].get<double>() >= .98)
                    return fail("Модель уже сохраняется; дождитесь завершения", 409);
            }
            worker.request_stop();
            return json({{"accepted", true}});
        }
        if (path == "/api/v1/audit") {
            if (s.role == "analyst")
                return fail("Журнал доступен оператору и руководителю", 403);
            std::lock_guard lock(audit_mutex);
            return json({{"entries", audit}});
        }
        if (path == "/api/v1/route/manual" && method == drogon::Post) {
            if (s.role != "operator")
                return fail("Требуется роль оператора", 403);
            auto reason = body.value("reason", std::string());
            if (reason.size() < 5 || reason.size() > 500 ||
                reason.find_first_not_of(" \t\r\n") == std::string::npos)
                return fail("Укажите основание запроса (5–500 символов)", 400);
            log(s, "route.manual", 0, reason);
            const auto &points = body.at("points");
            const bool weighted =
                body.contains("profile") ||
                std::any_of(points.begin(), points.end(), [](const auto &point) {
                    return point.contains("detected") || point.contains("p_detect") ||
                           point.contains("source") || point.contains("confidence") ||
                           point.contains("accuracy_m");
                });
            auto route = weighted ? reconstruct_evidence(graph, points,
                                                         body.value("profile", std::string("auto")))
                                  : reconstruct_manual(graph, points);
            return json(route, route.contains("error") ? 422 : 200);
        }
        auto data = dataset.load();
        if (path == "/api/v1/summary")
            return json(data ? summary(*data) : Json{{"ready", false}});
        if (!data)
            return fail("Выполняется первая генерация данных", 503);
        const auto &d = *data;
        if (path == "/api/v1/map/metro")
            return json(graph.metro.geojson());
        if (path == "/api/v1/map/edges") {
            auto features = graph.geojson();
            auto bbox = req->getParameter("bbox");
            if (!bbox.empty()) {
                std::replace(bbox.begin(), bbox.end(), ',', ' ');
                std::istringstream in(bbox);
                double x1, y1, x2, y2;
                if (!(in >> x1 >> y1 >> x2 >> y2) || x1 >= x2 || y1 >= y2)
                    return fail("bbox: запад,юг,восток,север", 400);
                Json filtered = Json::array();
                for (const auto &f : features["features"]) {
                    auto id = f["properties"]["edge_id"].get<uint64_t>();
                    auto p = graph.nodes[graph.edges[id].src].point;
                    if (p.lon >= x1 && p.lon <= x2 && p.lat >= y1 && p.lat <= y2)
                        filtered.push_back(f);
                }
                features["features"] = filtered;
            }
            return json(features);
        }
        if (path == "/api/v1/observers") {
            Json out = Json::array();
            for (const auto &o : d.observers)
                out.push_back(
                    {{"id", o.id},
                     {"code", o.code},
                     {"name", o.name},
                     {"type", o.type},
                     {"format", o.format},
                     {"owner", o.owner},
                     {"lat", o.point.lat},
                     {"lon", o.point.lon},
                     {"edge_id", o.edge == no_road ? Json(nullptr) : Json(o.edge)},
                     {"p_detect", o.p_detect},
                     {"accuracy_m", o.sigma_m},
                     {"radius_m", o.radius_m},
                     {"enabled", o.enabled},
                     {"active_from", iso_time(o.active_from)},
                     {"active_to", iso_time(o.active_to)},
                     {"station", o.station},
                     {"hierarchy", Json::array({o.owner, o.name, o.code, "Канал наблюдений"})}});
            return json({{"observers", out}});
        }
        if (path == "/api/v1/flow/count" && method == drogon::Post)
            return json(count_flow(d, graph, body, true, analytics));
        if (path == "/api/v1/flow/compare" && method == drogon::Post)
            return json(compare_flow(d, graph, body, analytics));
        if (path == "/api/v1/route/shortest" && method == drogon::Post) {
            auto point = [](const Json &v) { return Point{v.at("lat"), v.at("lon")}; };
            auto ids = graph.path(graph.nearest_node(point(body.at("from"))),
                                  graph.nearest_node(point(body.at("to"))));
            if (ids.empty())
                return fail("Между точками нет маршрута", 404);
            const auto at = body.contains("at") ? parse_time(body.at("at")) : d.start;
            return json(graph.route_json(ids, at));
        }
        if (path == "/api/v1/route/isochrone" && method == drogon::Post) {
            auto p = body.at("point");
            double sec = body.value("seconds", 900.0);
            if (sec <= 0 || sec > 7200)
                return fail("Время достижимости: 1–7200 секунд", 400);
            auto ids = graph.reachable(graph.nearest_node({p.at("lat"), p.at("lon")}), sec);
            return json(ids.empty() ? feature_collection(Json::array())
                                    : graph.geojson(ids, false));
        }
        if (path == "/api/v1/subjects/examples") {
            if (s.role != "operator")
                return fail("Индивидуальные данные доступны оператору", 403);
            Json out = Json::array();
            for (size_t i = 0; i < std::min<size_t>(30, d.agents.size()); ++i) {
                const auto &a = d.agents[i];
                auto it = d.by_entity.find(a.entity);
                std::set<std::string> metro_days, bus_days;
                if (it != d.by_entity.end()) {
                    for (auto index : it->second) {
                        const auto &o = d.observations[index];
                        if (o.source_id != 6)
                            continue;
                        const auto day = iso_time(o.ts_ms + 10800000).substr(0, 10);
                        if (o.meta.value("mode", "") == "metro")
                            metro_days.insert(day);
                        if (o.meta.value("mode", "") == "bus")
                            bus_days.insert(day);
                    }
                }
                out.push_back({{"entity_id", a.entity},
                               {"plate", a.ids[0]},
                               {"kind", a.kind},
                               {"metro_days", metro_days},
                               {"bus_days", bus_days},
                               {"observations", it == d.by_entity.end() ? 0 : it->second.size()}});
            }
            log(s, "subject.examples", 0, "Демонстрационные синтетические субъекты");
            return json({{"subjects", out}});
        }
        if (path.rfind("/api/v1/subject/", 0) == 0 || path == "/api/v1/route/traversal") {
            if (s.role != "operator")
                return fail("Требуется роль оператора", 403);
            auto reason = method == drogon::Post ? body.value("reason", std::string())
                                                 : req->getParameter("reason");
            if (reason.size() < 5 || reason.size() > 500)
                return fail("Укажите основание запроса (5–500 символов)", 400);
            if (path == "/api/v1/subject/resolve") {
                auto id = req->getParameter("id"), type = req->getParameter("type");
                uint64_t entity = 0;
                if (type == "entity_id") {
                    try {
                        entity = std::stoull(id);
                    } catch (...) {
                        return fail("entity_id должен быть числом", 400);
                    }
                    if (!d.by_entity.contains(entity))
                        entity = 0;
                } else {
                    auto hash = pseudonym(id, key);
                    auto it = d.identity.find(hash);
                    if (it != d.identity.end())
                        entity = it->second;
                    else if (auto found = d.identity.find(id); found != d.identity.end())
                        entity = found->second;
                }
                log(s, "subject.resolve", entity, reason);
                if (!entity)
                    return fail("Субъект не найден. Проверьте идентификатор или выберите пример.",
                                404);
                return json({{"entity_id", entity}, {"confidence", 1.0}});
            }
            if (path == "/api/v1/route/traversal") {
                auto entity = body.at("entity_id").get<uint64_t>();
                log(s, "route.traversal", entity, reason);
                return json(traversal(d, graph, entity, parse_time(body.at("from")),
                                      parse_time(body.at("to"))));
            }
            auto rest = path.substr(16);
            auto slash = rest.find('/');
            if (slash == std::string::npos)
                return fail("Неизвестный путь", 404);
            uint64_t entity = std::stoull(rest.substr(0, slash));
            auto action = rest.substr(slash + 1);
            log(s, "subject." + action, entity, reason);
            if (action == "track") {
                int64_t from = req->getParameter("from").empty()
                                   ? d.start
                                   : parse_time(req->getParameter("from")),
                        to = req->getParameter("to").empty() ? d.end
                                                             : parse_time(req->getParameter("to"));
                if (from >= to || to - from > 7LL * 86400000)
                    return fail("Некорректный интервал", 400);
                return json(reconstruct(d, graph, entity, from, to));
            }
            if (action == "locate")
                return json(locate(d, graph, entity, parse_time(req->getParameter("at"))));
        }
        if (path == "/api/v1/quality/report") {
            if (s.role != "manager")
                return fail("Отчёт доступен руководителю", 403);
            std::lock_guard lock(quality_mutex);
            if (quality_cache.is_null() ||
                quality_cache.value("fingerprint", std::string()) != d.fingerprint)
                quality_cache = evaluate(d, graph, analytics);
            return json(quality_cache);
        }
        if (path == "/api/v1/export/raw") {
            if (s.role != "manager")
                return fail("Экспорт источников доступен руководителю", 403);
            auto source = std::stoi(req->getParameter("source"));
            if (source < 1 || source > 6)
                return fail("Источник: 1–6", 400);
            auto file = postgres ? postgres->native_export(d.storage_run_id, source)
                                 : export_native(d, source);
            auto r = drogon::HttpResponse::newHttpResponse();
            r->setContentTypeString(file.mime);
            r->setBody(file.body);
            r->addHeader("Content-Disposition", "attachment; filename=" + file.filename);
            return r;
        }
        return fail("Неизвестный API", 404);
    }
};
} // namespace trassa
int main(int argc, char **argv) {
    try {
        trassa::Server server;
        server.root = std::filesystem::current_path().string();
        server.runtime = server.root + "/.runtime";
        int port = 8080;
        for (int i = 1; i < argc; ++i) {
            std::string arg = argv[i];
            if (arg == "--root" && i + 1 < argc)
                server.root = argv[++i];
            else if (arg == "--port" && i + 1 < argc)
                port = std::stoi(argv[++i]);
            else if (arg == "--help") {
                std::cout << "trassa --root PATH --port 8080\n";
                return 0;
            }
        }
        server.runtime = server.root + "/.runtime";
        server.demo = !std::getenv("TRASSA_DEMO_AUTH") ||
                      std::string(std::getenv("TRASSA_DEMO_AUTH")) != "false";
        server.key = trassa::read_secret(server.runtime);
        server.graph.load(server.root + "/data/osm-network.json");
        server.mapping = std::make_unique<trassa::MappingEngine>(
            server.root + "/config/mappings.json", server.key);
        {
            std::ifstream f(server.runtime + "/audit.jsonl");
            std::string line;
            while (std::getline(f, line))
                try {
                    server.audit.push_back(trassa::Json::parse(line));
                } catch (...) {
                }
        }
        std::optional<trassa::SimConfig> config;
        if (const auto dsn = std::getenv("TRASSA_POSTGRES_DSN"); dsn && *dsn) {
            server.postgres = std::make_unique<trassa::PostgresStore>(dsn);
            server.postgres->migrate(server.root +
                                     "/db/migrations/postgres/002_native_storage.sql");
            config = server.postgres->latest_config();
        }
        if (!config) {
            std::ifstream f(server.runtime + "/config.json");
            if (f) {
                trassa::Json j;
                f >> j;
                config = trassa::parse_config(j);
            }
        }
        server.start_job(config.value_or(trassa::SimConfig{}));
        drogon::app().registerHandlerViaRegex(
            "/api/v1/.*",
            [&server](const drogon::HttpRequestPtr &req,
                      std::function<void(const drogon::HttpResponsePtr &)> &&callback) {
                try {
                    callback(server.handle(req));
                } catch (const nlohmann::json::exception &e) {
                    callback(server.fail("Некорректные поля JSON", 400));
                } catch (const std::invalid_argument &e) {
                    callback(server.fail(e.what(), 400));
                } catch (const std::exception &e) {
                    LOG_ERROR << e.what();
                    callback(server.fail(
                        e.what(),
                        std::string(e.what()) == "Генерация уже выполняется" ? 409 : 500));
                }
            },
            {drogon::Get, drogon::Post});
        drogon::app().registerHandler(
            "/metrics",
            [&server](const drogon::HttpRequestPtr &,
                      std::function<void(const drogon::HttpResponsePtr &)> &&cb) {
                auto data = server.dataset.load();
                std::string text =
                    "# HELP trassa_observations Observations in the active local read model\n# "
                    "TYPE trassa_observations gauge\ntrassa_observations " +
                    std::to_string(data ? data->observations.size() : 0) + "\ntrassa_agents " +
                    std::to_string(data ? data->agents.size() : 0) + "\ntrassa_ready " +
                    (data ? "1" : "0") + "\n";
                auto response = drogon::HttpResponse::newHttpResponse();
                response->setContentTypeString("text/plain; version=0.0.4");
                response->setBody(text + server.services.metrics());
                cb(response);
            },
            {drogon::Get});
        drogon::app().registerPostHandlingAdvice(
            [](const drogon::HttpRequestPtr &, const drogon::HttpResponsePtr &resp) {
                resp->addHeader("X-Content-Type-Options", "nosniff");
                resp->addHeader("Referrer-Policy", "strict-origin-when-cross-origin");
                resp->addHeader("X-Frame-Options", "DENY");
            });
        drogon::app()
            .setDocumentRoot(server.root + "/gateway/static")
            .setHomePage("index.html")
            .setUploadPath(server.runtime + "/uploads")
            .setClientMaxBodySize(1024 * 1024)
            .setLogLevel(trantor::Logger::kWarn)
            .setThreadNum(4)
            .addListener("0.0.0.0", port);
        std::cout << "АС ТРАССА: http://localhost:" << port << " · C++20 / Drogon · "
                  << server.storage_mode() << '\n'
                  << std::flush;
        drogon::app().run();
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
