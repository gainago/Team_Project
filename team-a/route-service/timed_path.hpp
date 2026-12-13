#pragma once
#include "common/travel.hpp"
#include "gis/graph.hpp"

namespace trassa {
// Keep the clipped geometry used for scoring so the map shows exactly that path.
struct TimedPath {
    std::vector<uint64_t> ids;
    std::vector<Point> points;
    std::vector<double> offsets;
    double distance{};

    explicit TimedPath(Point start) : points{start}, offsets{0} {}

    void append(Point p, double speed) {
        const double length = meters(points.back(), p);
        if (length < 1e-6)
            return;
        points.push_back(p);
        offsets.push_back(offsets.back() + length * 3.6 / speed);
        distance += length;
    }
    void traverse(const Edge &edge, int begin, int end, bool reverse, Point destination,
                  TravelMode mode, int64_t at) {
        const auto speed = speed_kmh(mode, edge.speed, at + std::llround(offsets.back() * 1000));
        const auto before = distance;
        for (int i = begin; reverse ? i >= end : i <= end; i += reverse ? -1 : 1)
            append(edge.geometry[i], speed);
        append(destination, speed);
        if (distance > before)
            ids.push_back(reverse && edge.bidirectional ? edge.id + 1 : edge.id);
    }
};

// Compare equal fractions along the polyline. Splitting a road into smaller
// edges or shifting a snap by a few metres must not create another itinerary.
struct PathSamples {
    std::array<Point, 9> samples;
    double length;

    PathSamples(const std::vector<Point> &points, double distance) : length(distance) {
        size_t j = 0;
        double before = 0;
        for (size_t i = 0; i < samples.size(); ++i) {
            const double target = distance * i / (samples.size() - 1);
            samples[i] = points.back();
            while (j + 1 < points.size()) {
                const auto a = points[j], b = points[j + 1];
                const auto segment = meters(a, b);
                if (segment > 0 && before + segment >= target) {
                    const double ratio = (target - before) / segment;
                    samples[i] = {std::lerp(a.lat, b.lat, ratio), std::lerp(a.lon, b.lon, ratio)};
                    break;
                }
                before += segment;
                ++j;
            }
        }
    }

    bool similar(const PathSamples &other) const {
        const double tolerance = std::clamp(.12 * std::max(length, other.length), 12., 90.);
        for (size_t i = 0; i < samples.size(); ++i)
            if (meters(samples[i], other.samples[i]) > tolerance)
                return false;
        return true;
    }
};
} // namespace trassa
