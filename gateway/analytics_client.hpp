#pragma once
#include "flow.hpp"
#include <atomic>
#include <drogon/HttpClient.h>
#include <trantor/net/EventLoopThread.h>

namespace trassa {
class AnalyticsClient {
  public:
    AnalyticsClient();
    Analytics callbacks();
    std::string metrics() const;

  private:
    struct Endpoint {
        drogon::HttpClientPtr client;
        std::atomic<uint64_t> success{}, fallback{};
        std::atomic<int64_t> retry_at{};
        Json request(const std::string &path, const Json &facts,
                     bool (*valid)(const Json &, const Json &), Json (*local)(const Json &));
    };
    // A synchronous call from a Drogon handler must use a different event loop.
    std::unique_ptr<trantor::EventLoopThread> loop;
    Endpoint flow, quality;
};
} // namespace trassa
