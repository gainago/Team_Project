#include "analytics_client.hpp"
#include <chrono>
#include <cstdlib>

namespace trassa {
namespace {
bool valid_flow(const Json &facts, const Json &result) {
    const auto &ci = result.at("ci90"), &hours = result.at("hours");
    const auto &input = facts.at("hours"), &people = result.at("people");
    if (result.size() != 5 || !people.is_number_unsigned() || people < facts.at("observed") ||
        !result.at("inferred").is_number_unsigned() ||
        (result.at("method") != "chapman" && result.at("method") != "coverage") || !ci.is_array() ||
        ci.size() != 2 || !ci[0].is_number_unsigned() || !ci[1].is_number_unsigned() ||
        ci[0] > people || ci[1] < people || !hours.is_array() || hours.size() != input.size())
        return false;
    for (size_t i = 0; i < input.size(); ++i)
        if (input[i].is_null() ? !hours[i].is_null() : !hours[i].is_number_unsigned())
            return false;
    return true;
}

bool valid_quality(const Json &facts, const Json &result) {
    const auto &scores = result.at("scores"), &metrics = result.at("metrics");
    const auto &rows = facts.at("windows");
    if (!scores.is_array() || scores.size() != rows.size() || metrics.size() != 6 ||
        !result.at("flow_samples").is_number_unsigned())
        return false;
    size_t valid = 0;
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto &error = scores[i].at("error");
        bool include = rows[i].at("truth") != 0;
        if (!scores[i].at("covered").is_boolean() ||
            (include ? !error.is_number() || error < 0 : !error.is_null()))
            return false;
        valid += include;
    }
    auto metric = [&](const char *name, bool present, bool fraction = false) {
        const auto &value = metrics.at(name);
        if (!present)
            return value.is_null();
        return value.is_number() && value >= 0 && (!fraction || value <= 1);
    };
    const bool positions = !facts.at("position_errors_m").empty();
    return result.at("flow_samples") == valid && metric("flow_mape", valid) &&
           metric("ci90_coverage", valid, true) &&
           metric("identity_precision", facts.at("linked") != 0, true) &&
           metric("route_edge_recall", facts.at("total_m") != 0, true) &&
           metric("position_mean_m", positions) && metric("position_median_m", positions);
}

int64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
} // namespace

AnalyticsClient::AnalyticsClient() {
    auto configure = [&](Endpoint &endpoint, const char *name) {
        const char *url = std::getenv(name);
        if (!url || !*url)
            return;
        if (!loop) {
            loop = std::make_unique<trantor::EventLoopThread>("analytics");
            loop->run();
        }
        endpoint.client = drogon::HttpClient::newHttpClient(url, loop->getLoop());
        if (!endpoint.client)
            throw std::invalid_argument(std::string("Invalid ") + name);
    };
    configure(flow, "TRASSA_FLOW_URL");
    configure(quality, "TRASSA_QUALITY_URL");
}

Json AnalyticsClient::Endpoint::request(const std::string &path, const Json &facts,
                                        bool (*valid)(const Json &, const Json &),
                                        Json (*local)(const Json &)) {
    if (now_ms() >= retry_at) {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setPath(path);
        req->setContentTypeCode(drogon::CT_APPLICATION_JSON);
        req->setBody(facts.dump());
        auto [status, response] = client->sendRequest(req, 2.0);
        if (status == drogon::ReqResult::Ok && response &&
            response->getStatusCode() == drogon::k200OK && response->getBody().size() <= 65536) {
            try {
                auto result = Json::parse(response->getBody());
                if (valid(facts, result)) {
                    ++success;
                    return result;
                }
            } catch (const Json::exception &) {
                // Incomplete or malformed data is never forwarded to the public API.
            }
        }
        // An evaluation has up to 36 windows. Avoid waiting on a failed service for every one.
        retry_at = now_ms() + 5000;
    }
    ++fallback;
    return local(facts);
}

Analytics AnalyticsClient::callbacks() {
    Analytics a;
    if (flow.client)
        a.flow = [this](const Json &facts) {
            return flow.request("/v1/flow", facts, valid_flow, estimate_flow);
        };
    if (quality.client)
        a.quality = [this](const Json &facts) {
            return quality.request("/v1/quality", facts, valid_quality, score_quality);
        };
    return a;
}

std::string AnalyticsClient::metrics() const {
    return "trassa_flow_remote_success_total " + std::to_string(flow.success.load()) +
           "\ntrassa_flow_fallback_total " + std::to_string(flow.fallback.load()) +
           "\ntrassa_quality_remote_success_total " + std::to_string(quality.success.load()) +
           "\ntrassa_quality_fallback_total " + std::to_string(quality.fallback.load()) + "\n";
}
} // namespace trassa
