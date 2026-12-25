// Copyright 2026 The Cutefish developers.
// PQ inverse EOTF and pixel packing adapted from cutefish-compositor's
// tests/hdr-probe/probe.cpp (BSD-style license; see LICENSE).
#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace cutefish::hdrpreview {

struct Options {
    std::string output;
    unsigned peak = 0;
    unsigned white = 0;
};

inline std::optional<Options> parse(int argc, char **argv)
{
    if (argc != 7) return {};
    Options o;
    for (int i = 1; i < argc; i += 2) {
        std::string_view name(argv[i]), value(argv[i+1]);
        if (name == "--output") {
            if (!o.output.empty() || value.empty() || value.size() > 128
                || value.find_first_of("\r\n") != value.npos) return {};
            o.output = value;
        } else {
            auto *target = name == "--peak" ? &o.peak : name == "--sdr-white" ? &o.white : nullptr;
            if (!target || *target || value.empty()) return {};
            const auto result = std::from_chars(value.data(), value.data()+value.size(), *target);
            if (result.ec != std::errc{} || result.ptr != value.data()+value.size() || *target == 0)
                return {};
        }
    }
    if (o.output.empty() || o.peak < 100 || o.peak > 10000
        || o.white < 80 || o.white > 500 || o.white > o.peak) return {};
    return o;
}

inline double pq(double nits)
{
    constexpr double m1 = 2610.0 / 16384;
    constexpr double m2 = 2523.0 / 32;
    constexpr double c1 = 3424.0 / 4096;
    constexpr double c2 = 2413.0 / 128;
    constexpr double c3 = 2392.0 / 128;
    const double y = std::pow(std::clamp(nits, 0.0, 10000.0) / 10000, m1);
    return std::pow((c1 + c2 * y) / (1 + c3 * y), m2);
}

inline uint32_t quantize(double value, uint32_t max)
{
    return uint32_t(std::lround(std::clamp(value, 0.0, 1.0) * max));
}

inline uint32_t rgb(double r, double g, double b, bool xr30)
{
    const uint32_t max = xr30 ? 1023 : 255;
    const int bits = xr30 ? 10 : 8;
    return (xr30 ? 3u << 30 : 0xffu << 24) | quantize(r, max) << (2 * bits)
            | quantize(g, max) << bits | quantize(b, max);
}

// Bound all allocations before multiplication; ensure patches have usable area.
inline bool validSize(int w, int h)
{
    return w >= 320 && h >= 240 && w <= 8192 && h <= 8192
        && int64_t(w) * h <= 16 * 1024 * 1024;
}

// Small neutral HDR patches and a low-light gradient, on an almost-black
// background. Peak is deliberately capped at 1000 nits even for brighter
// displays; no full-field highlight, animation, or flashing test.
inline uint32_t hdrPixel(int x, int y, int w, int h, const Options &o)
{
    const double u = (x + .5) / w, v = (y + .5) / h;
    const double peak = std::min(o.peak, 1000u);
    const double white = std::min(double(o.white), peak);
    double nits = .05;
    if (v >= .16 && v < .20 && u >= .20 && u < .80) {
        // Low-power BT.2020 primary/secondary patches, each with active
        // channels capped at 100 nits (not 100-nit neutral luminance).
        const double band=(u-.20)*6/.60;
        constexpr std::array<unsigned,6> masks{4,2,1,6,3,5};
        if (band-std::floor(band)<.82) {
            const auto mask=masks[std::min<size_t>(size_t(band),masks.size()-1)];
            const double level=pq(std::min(white,100.));
            return rgb(mask&4?level:0,mask&2?level:0,mask&1?level:0,true);
        }
    }
    if (v >= .26 && v < .38 && u >= .1 && u < .9) {
        const double band = (u-.1)*8/.8;
        if (band - std::floor(band) < .82) {
            const std::array<double,8> levels{0,.1,1,10,white,.5*(white+peak),.75*peak+.25*white,peak};
            nits = levels[std::min<size_t>(size_t(band),levels.size()-1)];
        }
    } else if (v >= .44 && v < .50 && u >= .1 && u < .9) {
        // Code ramp (0 to ten nits), not a linear luminance ramp.
        const double e = pq(10)*(u-.1)/.8;
        return rgb(e,e,e,true);
    } else if (v >= .55 && v < .59 && u >= .25 && u < .75) {
        // Match the sRGB white reference below at its effective HDR white.
        nits = white;
    }
    const double e = pq(nits);
    return rgb(e,e,e,true);
}

inline uint32_t sdrPixel(int x, int w)
{
    // Reference color encoding is separate: sRGB XRGB8888, not PQ with a
    // guessed paper-white. The compositor maps full white into HDR.
    const double u = (x+.5)/w;
    const double level = u < .25 ? .25 : u < .5 ? .5 : 1.;
    return rgb(level,level,level,false);
}

enum class Command { Continue, Go, Stop, Invalid };
struct Control {
    std::string line;
    bool go = false;
    Command feed(std::string_view chunk, bool canGo) {
        bool start = false;
        for (char ch : chunk) {
            if (ch == '\n') {
                if (line == "STOP 1") return Command::Stop;
                if (line != "GO 1" || go || !canGo) return Command::Invalid;
                go = start = true;
                line.clear();
            } else {
                if (line.size() >= 6) return Command::Invalid;
                line += ch;
            }
        }
        return start && line.empty() ? Command::Go : Command::Continue;
    }
};

} // namespace cutefish::hdrpreview
