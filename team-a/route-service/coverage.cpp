#include "route.hpp"

namespace trassa {
double miss_loss(const Observer &s, const std::vector<Point> &geometry, int64_t from_ms,
                 int64_t to_ms, double duration_s, const std::vector<double> &offsets) {
    if (!s.enabled || s.p_detect <= 0 || s.radius_m <= 0 || geometry.empty() ||
        s.active_to <= from_ms || s.active_from >= to_ms || s.active_to <= s.active_from ||
        to_ms <= from_ms)
        return 0;
    const auto penalty = [&](double probability) {
        return -std::log1p(-std::clamp(s.p_detect * probability, 0., 1. - 1e-9));
    };
    if (geometry.size() == 1)
        return meters(geometry.front(), s.point) <= s.radius_m ? penalty(1) : 0;

    // Unknown departure time is uniform over the spare time in the interval.
    // Intersect the actual polyline with the circle, then union the possible
    // departures so a single crossing cannot be charged once per road vertex.
    const double interval = (to_ms - from_ms) / 1000.;
    const double duration = std::clamp(duration_s, 0., interval);
    const double slack = interval - duration;
    const double start = (std::max(s.active_from, from_ms) - from_ms) / 1000.;
    const double end = (std::min(s.active_to, to_ms) - from_ms) / 1000.;
    const double scale = std::cos(s.point.lat * 3.141592653589793 / 180.);
    auto local = [&](Point p) {
        return std::pair{(p.lon - s.point.lon) * scale * 111195., (p.lat - s.point.lat) * 111195.};
    };
    std::vector<double> lengths;
    const bool timed = offsets.size() == geometry.size() && offsets.back() > 0;
    if (!timed) {
        lengths.reserve(geometry.size());
        lengths.push_back(0);
        for (size_t i = 1; i < geometry.size(); ++i)
            lengths.push_back(lengths.back() + meters(geometry[i - 1], geometry[i]));
        if (lengths.back() == 0)
            return meters(geometry.front(), s.point) <= s.radius_m ? penalty(1) : 0;
    }
    const auto &ticks = timed ? offsets : lengths;
    const auto seconds = duration / ticks.back();
    double covered = 0, right = 0;
    // Later positions imply earlier departures, so scan the geometry backwards.
    for (size_t i = geometry.size() - 1; i > 0; --i) {
        const auto [x, y] = local(geometry[i - 1]);
        const auto [u, v] = local(geometry[i]);
        const double r = s.radius_m;
        if (std::min(x, u) > r || std::max(x, u) < -r ||
            std::min(y, v) > r || std::max(y, v) < -r)
            continue;
        const double dx = u - x, dy = v - y;
        const double a = dx * dx + dy * dy, b = dx * x + dy * y;
        const double det = b * b - a * (x * x + y * y - r * r);
        if (a == 0 || det < 0)
            continue;
        const double first = std::max(0., (-b - std::sqrt(det)) / a);
        const double last = std::min(1., (-b + std::sqrt(det)) / a);
        if (first > last)
            continue;
        const auto time = [&](double t) {
            return std::lerp(ticks[i - 1], ticks[i], t) * seconds;
        };
        const double low = start - time(last), high = end - time(first);
        if (slack == 0) {
            if (low <= 0 && high > 0)
                return penalty(1);
            continue;
        }
        const double limit = std::min(high, slack);
        covered += std::max(0., limit - std::max(right, low));
        right = std::max(right, limit);
    }
    return slack > 0 ? penalty(covered / slack) : 0.;
}
} // namespace trassa
