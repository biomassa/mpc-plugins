// linn_lights.h - LinnStrument pad light patterns for a Scala scale: a C++ port of linn.lights.js (Max,
// ~/Dropbox/musicstuff/Max 9/linnstrument/javascript/linn.lights.js, spec docs/light-schemes.md), which follows
// linnkit (internal/lights). Patterns: root, ji, kite, factors, steps, consonance, harmonics.
//
// SPDX-License-Identifier: MIT
//
// Every pattern gives each scale degree a LinnStrument colour (CC 22 value) and a short label. A pad shows the
// colour of the degree it plays. Allocates: call from a worker thread, never from process().

#ifndef SCALAMPE_LINN_LIGHTS_H
#define SCALAMPE_LINN_LIGHTS_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace linn {

// CC 22 colours
enum Colour { kOff = 0, kRed = 1, kYellow = 2, kGreen = 3, kCyan = 4, kBlue = 5, kMagenta = 6, kWhite = 8,
              kOrange = 9, kLime = 10, kPink = 11 };
constexpr int kRootColour = kMagenta;   // user 2026-12-02: magenta, fixed

enum Pattern { kRoot = 0, kJi, kKite, kFactors, kSteps, kConsonance, kHarmonics, kPatterns };

struct Ratio { long n = 0, d = 0; bool ok() const { return n > 0 && d > 0; } };

// A .scl file as linnkit / linn.lights read it: degree 0 = 1/1, cents[d] of degrees 0..n-1, the ratio of each
// written degree (none for cents), and the period (the last pitch).
struct Scl
{
    std::vector<double> cents;
    std::vector<Ratio> ratios;
    double period = 1200.0;
    int n() const { return (int)cents.size(); }
};

namespace detail {

inline long gcd(long a, long b) { while (b) { const long t = a % b; a = b; b = t; } return a < 0 ? -a : a; }
inline long largestPrime(long x)
{
    long lp = 1;
    for (long p = 2; p * p <= x; ++p)
        while (x % p == 0) { lp = p; x /= p; }
    return x > 1 ? x : lp;
}
inline long primeLimit(long n, long d) { return std::max(largestPrime(n), largestPrime(d)); }
inline long oddPart(long x) { while (x > 0 && x % 2 == 0) x /= 2; return x; }

// one pitch field: the leading run of 0-9 + - . / ; cents if it has a '.', else n/d or n
inline bool pitch(const std::string& field, double& cents, Ratio& r)
{
    size_t e = 0;
    while (e < field.size() && std::string("0123456789+-./").find(field[e]) != std::string::npos) ++e;
    const std::string f = field.substr(0, e);
    if (f.empty()) return false;
    r = Ratio();
    if (f.find('.') != std::string::npos) { cents = std::atof(f.c_str()); return true; }
    const size_t sl = f.find('/');
    long num = std::atol(f.substr(0, sl).c_str()), den = sl == std::string::npos ? 1 : std::atol(f.substr(sl + 1).c_str());
    if (num <= 0 || den <= 0) return false;
    const long g = gcd(num, den);
    num /= g; den /= g;
    r.n = num; r.d = den;
    cents = 1200.0 * std::log2((double)num / (double)den);
    return true;
}

} // namespace detail

// "!" lines are comments, then a description, the note count, one pitch per line. False if it does not parse.
inline bool readScl(const std::string& text, Scl& out)
{
    std::vector<std::string> body;
    size_t i = 0;
    while (i <= text.size())
    {
        size_t j = text.find('\n', i);
        if (j == std::string::npos) j = text.size();
        std::string line = text.substr(i, j - i);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t a = line.find_first_not_of(" \t");
        if (!(a != std::string::npos && line[a] == '!')) body.push_back(line);
        i = j + 1;
    }
    auto first = [](const std::string& s) {
        const size_t a = s.find_first_not_of(" \t");
        if (a == std::string::npos) return std::string();
        const size_t b = s.find_first_of(" \t", a);
        return s.substr(a, b == std::string::npos ? std::string::npos : b - a);
    };
    if (body.size() < 2) return false;
    const int n = std::atoi(first(body[1]).c_str());
    if (n <= 0) return false;
    std::vector<std::pair<double, Ratio>> p;
    for (size_t k = 2; k < body.size() && (int)p.size() < n; ++k)
    {
        double c; Ratio r;
        if (detail::pitch(first(body[k]), c, r)) p.push_back({c, r});
    }
    if ((int)p.size() != n) return false;
    out.cents.assign(1, 0.0);
    out.ratios.assign(1, Ratio{1, 1});
    for (int k = 1; k < n; ++k) { out.cents.push_back(p[(size_t)k - 1].first); out.ratios.push_back(p[(size_t)k - 1].second); }
    out.period = p[(size_t)n - 1].first;
    return true;
}

// one colour and label per degree
struct Swatch { int colour = kOff; std::string label; };

class Painter
{
public:
    explicit Painter(const Scl& s) : s_(s) {}

    double tolerance() const { return std::min(15.0, 0.35 * s_.period / s_.n()); }

    // the degree closest to a pitch within the period, and the error (degree minus pitch)
    std::pair<int, double> nearestDegree(double c) const
    {
        int best = 0;
        double err = INFINITY;
        for (int i = 0; i < s_.n(); ++i)
            if (std::fabs(s_.cents[(size_t)i] - c) < std::fabs(err)) { best = i; err = s_.cents[(size_t)i] - c; }
        return {best, err};
    }

    std::vector<Swatch> swatches(int pattern, int limit, bool harm32, bool subharm) const
    {
        switch (pattern)
        {
            case kJi: return ji(limit);
            case kKite: return kite(limit);
            case kFactors: return factors(limit);
            case kSteps: return steps();
            case kConsonance: return consonance();
            case kHarmonics: return harmonics(harm32, subharm);
            default: { std::vector<Swatch> sw((size_t)s_.n()); sw[0] = {kRootColour, "R"}; return sw; }
        }
    }

    // a one-line legend of the pattern's colours (the screen shows it)
    static std::string legend(int pattern, int limit, bool harm32, bool subharm)
    {
        switch (pattern)
        {
            case kJi: return "R root, 3 white, 5 green, 7 blue, 11 orange, 13 yellow (limit " + std::to_string(limit) + ")";
            case kKite: return "wa white, yo yellow, gu green, zo blue, ru red, ilo lime, lu orange, tho pink, thu cyan";
            case kFactors: return "3 red, 5 green, 7 blue, 35 yellow, 57 cyan, 37 magenta, 357 white";
            case kSteps: return "step sizes: largest white, smallest blue";
            case kConsonance: return "odd limit <=5 white, <=9 green, <=15 blue, higher cyan";
            case kHarmonics: return std::string("harmonics ") + (harm32 ? "16-32" : "1-16") + " yellow" + (subharm ? ", subharmonics blue, both white" : "");
            default: return "R root";
        }
    }

private:
    const Scl& s_;

    static std::vector<std::array<long, 3>> justRatios(long lim, long maxHeight)
    {
        std::vector<std::array<long, 3>> out;
        for (long d = 1; d <= 32; ++d)
            for (long n = d + 1; n < 2 * d; ++n)
            {
                if (detail::gcd(n, d) != 1 || n * d > maxHeight) continue;
                const long pl = detail::primeLimit(n, d);
                if (pl >= 3 && pl <= lim) out.push_back({n, d, pl});
            }
        std::stable_sort(out.begin(), out.end(), [](const std::array<long, 3>& x, const std::array<long, 3>& y) {
            return x[2] != y[2] ? x[2] < y[2] : x[0] * x[1] < y[0] * y[1];
        });
        return out;
    }

    // ji: each degree by the prime limit of its ratio (written, or the simplest just ratio within tolerance)
    std::vector<Swatch> ji(long lim) const
    {
        const int n = s_.n();
        const double tol = std::min(15.0, 0.35 * s_.period / n);
        std::vector<long> family((size_t)n, 0);   // 0 undecided, -1 off
        family[0] = 1;
        for (int d = 1; d < n; ++d)
        {
            const Ratio& r = s_.ratios[(size_t)d];
            if (!r.ok()) continue;
            const long pl = detail::primeLimit(r.n, r.d);
            family[(size_t)d] = pl >= 3 && pl <= lim ? pl : -1;
        }
        for (const auto& jr : justRatios(lim, 400))
        {
            const double c = 1200.0 * std::log2((double)jr[0] / (double)jr[1]);
            if (c >= s_.period) continue;
            const auto [d, err] = nearestDegree(c);
            if (d > 0 && std::fabs(err) <= tol && family[(size_t)d] == 0) family[(size_t)d] = jr[2];
        }
        std::vector<Swatch> sw((size_t)n);
        for (int d = 0; d < n; ++d)
        {
            const long f = family[(size_t)d];
            if (f == 1) sw[(size_t)d] = {kRootColour, "R"};
            else if (f > 1)
            {
                const int c = f == 3 ? kWhite : f == 5 ? kGreen : f == 7 ? kBlue : f == 11 ? kOrange : f == 13 ? kYellow : kOff;
                sw[(size_t)d] = {c, std::to_string(f)};
            }
        }
        return sw;
    }

    // the ratio of each degree as ji reads it (kite, factors)
    std::vector<Ratio> jiRatios(long lim) const
    {
        const int n = s_.n();
        const double tol = tolerance();
        std::vector<Ratio> out((size_t)n);
        std::vector<bool> decided((size_t)n, false);
        out[0] = {1, 1};
        decided[0] = true;
        for (int d = 1; d < n; ++d)
        {
            const Ratio& r = s_.ratios[(size_t)d];
            if (!r.ok()) continue;
            decided[(size_t)d] = true;
            const long pl = detail::primeLimit(r.n, r.d);
            if (pl >= 3 && pl <= lim) out[(size_t)d] = r;
        }
        for (const auto& jr : justRatios(lim, 400))
        {
            const double c = 1200.0 * std::log2((double)jr[0] / (double)jr[1]);
            if (c >= s_.period) continue;
            const auto [d, err] = nearestDegree(c);
            if (d > 0 && std::fabs(err) <= tol && !decided[(size_t)d]) { out[(size_t)d] = {jr[0], jr[1]}; decided[(size_t)d] = true; }
        }
        return out;
    }

    std::vector<Swatch> kite(long lim) const
    {
        const std::vector<Ratio> rs = jiRatios(lim);
        std::vector<Swatch> sw(rs.size());
        for (size_t d = 1; d < rs.size(); ++d)
        {
            if (!rs[d].ok()) continue;
            const long num = detail::largestPrime(rs[d].n), den = detail::largestPrime(rs[d].d), p = std::max(num, den);
            const bool over = num > den;
            if (p < 5) sw[d] = {kWhite, "wa"};
            else if (p == 5) sw[d] = over ? Swatch{kYellow, "yo"} : Swatch{kGreen, "gu"};
            else if (p == 7) sw[d] = over ? Swatch{kBlue, "zo"} : Swatch{kRed, "ru"};
            else if (p == 11) sw[d] = over ? Swatch{kLime, "ilo"} : Swatch{kOrange, "lu"};
            else if (p == 13) sw[d] = over ? Swatch{kPink, "tho"} : Swatch{kCyan, "thu"};
        }
        sw[0] = {kRootColour, "R"};
        return sw;
    }

    std::vector<Swatch> factors(long lim) const
    {
        const std::vector<Ratio> rs = jiRatios(lim);
        std::vector<Swatch> sw(rs.size());
        for (size_t d = 1; d < rs.size(); ++d)
        {
            if (!rs[d].ok()) continue;
            std::string label;
            for (long p : {3L, 5L, 7L}) if (rs[d].n % p == 0 || rs[d].d % p == 0) label += std::to_string(p);
            const int c = label == "3" ? kRed : label == "5" ? kGreen : label == "7" ? kBlue : label == "35" ? kYellow
                        : label == "57" ? kCyan : label == "37" ? kMagenta : label == "357" ? kWhite : -1;
            if (c >= 0) sw[d] = {c, label};
        }
        sw[0] = {kOff, "R"};   // magenta already means 3 x 7
        return sw;
    }

    std::vector<Swatch> steps() const
    {
        const int n = s_.n();
        std::vector<double> st((size_t)n);
        for (int d = 0; d < n; ++d) st[(size_t)d] = (d + 1 < n ? s_.cents[(size_t)d + 1] : s_.period) - s_.cents[(size_t)d];
        std::vector<double> v = st;
        std::sort(v.begin(), v.end());
        std::vector<double> lows;
        size_t start = 0;
        for (size_t i = 0; i < v.size(); ++i)
        {
            if (i == 0) lows.push_back(v[i]);
            else if (v[i] - v[start] > 0.5) { start = i; lows.push_back(v[i]); }
        }
        const int k = (int)lows.size();
        static const int middle[6] = {kGreen, kCyan, kYellow, kOrange, kLime, kPink};
        std::vector<Swatch> sw((size_t)n);
        for (int d = 0; d < n; ++d)
        {
            int g = 0;
            for (int j = 0; j < k; ++j) if (st[(size_t)d] >= lows[(size_t)j]) g = j;
            const int c = k - 1 - g;
            const int col = c == 0 ? kWhite : c == k - 1 ? kBlue : middle[(c - 1) % 6];
            const char* lsm[3] = {"L", "M", "s"};
            const std::string label = k == 1 ? "L" : k == 2 ? (c == 0 ? "L" : "s") : k == 3 ? lsm[c] : std::to_string(c + 1);
            sw[(size_t)d] = {col, label};
        }
        sw[0] = {kRootColour, "R"};
        return sw;
    }

    // the simplest ratio (smallest n*d; up to 23-limit, odd limit 63, denominator 64) within tol cents
    static Ratio nearestRatio(double cents, double tol)
    {
        const int octaves = std::min((int)std::ceil((std::max(cents, 0.0) + tol) / 1200.0) + 1, 4);
        Ratio best;
        double bestErr = 0;
        for (long d = 1; d <= 64; ++d)
            for (long n = d; n < d * (1L << octaves); ++n)
            {
                if (detail::gcd(n, d) != 1 || detail::primeLimit(n, d) > 23 || std::max(detail::oddPart(n), detail::oddPart(d)) > 63) continue;
                const double e = std::fabs(1200.0 * std::log2((double)n / (double)d) - cents);
                if (e > tol) continue;
                if (!best.ok() || n * d < best.n * best.d || (n * d == best.n * best.d && e < bestErr)) { best = {n, d}; bestErr = e; }
            }
        return best;
    }

    std::vector<Swatch> consonance() const
    {
        const double tol = tolerance();
        std::vector<Swatch> sw((size_t)s_.n());
        for (int d = 1; d < s_.n(); ++d)
        {
            Ratio r = s_.ratios[(size_t)d];
            if (!r.ok()) r = nearestRatio(s_.cents[(size_t)d], tol);
            if (!r.ok()) continue;
            const long ol = std::max(detail::oddPart(r.n), detail::oddPart(r.d));
            sw[(size_t)d] = {ol <= 5 ? kWhite : ol <= 9 ? kGreen : ol <= 15 ? kBlue : kCyan, std::to_string(r.n) + "/" + std::to_string(r.d)};
        }
        sw[0] = {kRootColour, "R"};
        return sw;
    }

    std::vector<Swatch> harmonics(bool harm32, bool subharm) const
    {
        const int n = s_.n();
        const double period = s_.period, tol = tolerance();
        auto place = [&](double c) {
            c = std::fmod(c, period);
            if (c < 0) c += period;
            auto [d, err] = nearestDegree(c);
            if (std::fabs(period - c) < std::fabs(err)) { d = 0; err = period - c; }
            return std::fabs(err) <= tol ? d : -1;
        };
        std::vector<int> harm((size_t)n, 0), sub((size_t)n, 0);
        const int lo = harm32 ? 16 : 1, hi = harm32 ? 32 : 16;
        for (int h = lo; h <= hi; ++h)
        {
            const double c = 1200.0 * std::log2((double)h);
            int d = place(c);
            if (d >= 0 && !harm[(size_t)d]) harm[(size_t)d] = h;
            if (!subharm) continue;
            d = place(-c);
            if (d >= 0 && !sub[(size_t)d]) sub[(size_t)d] = h;
        }
        std::vector<Swatch> sw((size_t)n);
        for (int d = 0; d < n; ++d)
        {
            const int h = harm[(size_t)d], u = sub[(size_t)d];
            if (h && u) sw[(size_t)d] = {kWhite, std::to_string(h)};
            else if (h) sw[(size_t)d] = {kYellow, std::to_string(h)};
            else if (u) sw[(size_t)d] = {kBlue, "u" + std::to_string(u)};
        }
        sw[0] = {kRootColour, "R"};
        return sw;
    }
};

// Row starts (MIDI note of column 1 of rows 0..7, row 0 nearest the player): from the bottom-left note when set,
// else the root on row 4, column 1, moved to fit MIDI 0..127 (linnkit layout.RootLow).
inline void rowStarts(int offset, int rootNote, int bottomLeft, int out[8])
{
    int low = bottomLeft;
    if (low < 0)
    {
        low = rootNote - 3 * offset;
        const int span = 7 * offset + 25 - 1;
        if (low + span > 127) low = 127 - span;
        low = std::max(low, 0);
    }
    for (int r = 0; r < 8; ++r) out[r] = low + r * offset;
}

// the row offset nearest a fourth (498.04 cents) in steps of the scale (as linn.lights' default)
inline int defaultRowOffset(int n) { return std::max(1, std::min(25, (int)std::lround(n * 498.04 / 1200.0))); }

} // namespace linn

#endif
