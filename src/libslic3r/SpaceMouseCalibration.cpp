#include "SpaceMouseCalibration.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace Slic3r { namespace SpaceMouseCalibration {

namespace {

// Whole-field decimal parse: "", "+5", "300x" and "a" are all rejected because from_chars must consume the field.
bool parse_int(const std::string& field, int& out)
{
    if (field.empty())
        return false;
    const char *begin = field.data(), *end = field.data() + field.size();
    auto [ptr, ec] = std::from_chars(begin, end, out);
    return ec == std::errc{} && ptr == end;
}

} // namespace

bool operator==(const AxisCalibration& a, const AxisCalibration& b)
{
    return a.source == b.source && a.reversed == b.reversed && a.rest == b.rest && a.dead_zone == b.dead_zone && a.full_neg == b.full_neg &&
           a.full_pos == b.full_pos;
}
bool operator==(const Calibration& a, const Calibration& b)
{
    for (int i = 0; i < AxisCount; ++i)
        if (!(a.axes[i] == b.axes[i]))
            return false;
    return true;
}
bool is_usable(const Calibration& cal)
{
    bool present{false};
    std::array<bool, AxisCount> used{};
    long long min_full = 0, max_full = 0;
    for (const AxisCalibration& axis : cal.axes) {
        if (axis.source == AbsentSource)
            continue;
        if (axis.source < 0 || axis.source >= AxisCount || used[axis.source])
            return false;
        used[axis.source] = true;
        present           = true;
        if (axis.rest > 32767 || axis.rest < -32767)
            return false;
        if (axis.dead_zone < 1)
            return false;
        if (axis.full_neg < 1 || axis.full_neg > 65535)
            return false;
        if (axis.full_pos < 1 || axis.full_pos > 65535)
            return false;
        if ((long long) std::min(axis.full_neg, axis.full_pos) < 2 * (long long) axis.dead_zone)
            return false;
        const long long lo = std::min((long long) axis.full_neg, (long long) axis.full_pos);
        const long long hi = std::max((long long) axis.full_neg, (long long) axis.full_pos);
        if (!present || min_full == 0 || lo < min_full)
            min_full = lo;
        if (hi > max_full)
            max_full = hi;
    }
    if (!present)
        return false;
    return min_full * MaxFullRatio >= max_full;
}
std::string to_string(const Calibration& cal)
{
    std::string out = "v1";
    for (const AxisCalibration& axis : cal.axes) {
        out += ';';
        out += std::to_string(axis.source);
        out += ',';
        out += std::to_string(axis.reversed ? 1 : 0);
        out += ',';
        out += std::to_string(axis.rest);
        out += ',';
        out += std::to_string(axis.dead_zone);
        out += ',';
        out += std::to_string(axis.full_neg);
        out += ',';
        out += std::to_string(axis.full_pos);
    }
    return out;
}
std::optional<Calibration> from_string(const std::string& text)
{
    std::vector<std::string> parts;
    for (size_t start = 0;;) {
        const size_t pos = text.find(';', start);
        if (pos == std::string::npos) {
            parts.push_back(text.substr(start));
            break;
        }
        parts.push_back(text.substr(start, pos - start));
        start = pos + 1;
    }
    if (parts.size() != static_cast<size_t>(AxisCount) + 1 || parts[0] != "v1")
        return std::nullopt;
    Calibration cal{};
    for (int i = 0; i < AxisCount; ++i) {
        std::vector<std::string> fields;
        const std::string& entry = parts[static_cast<size_t>(i) + 1];
        for (size_t start = 0;;) {
            const size_t pos = entry.find(',', start);
            if (pos == std::string::npos) {
                fields.push_back(entry.substr(start));
                break;
            }
            fields.push_back(entry.substr(start, pos - start));
            start = pos + 1;
        }
        if (fields.size() != 6)
            return std::nullopt;
        int values[6]{};
        for (int k = 0; k < 6; ++k)
            if (!parse_int(fields[k], values[k]))
                return std::nullopt;
        if (values[1] != 0 && values[1] != 1)
            return std::nullopt;
        cal.axes[i] = AxisCalibration{values[0], values[1] != 0, values[2], values[3], values[4], values[5]};
    }
    if (!is_usable(cal))
        return std::nullopt;
    return cal;
}
std::array<double, AxisCount> apply(const Calibration& cal, const Raw& raw)
{
    std::array<double, AxisCount> out{};
    for (int c = 0; c < AxisCount; ++c) {
        const AxisCalibration& axis = cal.axes[c];
        if (axis.source == AbsentSource || axis.source < 0 || axis.source >= AxisCount) {
            out[c] = 0.;
            continue;
        }
        const double off  = static_cast<double>(raw[axis.source]) - static_cast<double>(axis.rest);
        const double past = std::fabs(off) - static_cast<double>(axis.dead_zone);
        if (past <= 0.) {
            out[c] = 0.;
            continue;
        }
        double span = static_cast<double>(off > 0. ? axis.full_pos : axis.full_neg) - static_cast<double>(axis.dead_zone);
        if (span <= 0.)
            span = 1.;
        double v = past * FullScale / span;
        v        = v < Knee ? v * v / (2. * Knee) : v - Knee / 2.; // soft entry, continuous at Knee
        v        = v * FullScale / (FullScale - Knee / 2.);        // full deflection maps back to exactly FullScale
        v        = std::clamp(v, 1., MaxOutput);                   // just past the dead zone gives at least 1 unit
        out[c]   = ((off < 0.) != axis.reversed) ? -v : v;
    }
    return out;
}
Motion to_motion(const Calibration& cal, const Raw& raw, Path path, double translation_deadzone, double rotation_deadzone)
{
    const std::array<double, AxisCount> q = apply(cal, raw);
    std::array<double, AxisCount> n{};
    for (int c = 0; c < AxisCount; ++c) {
        double v = q[c] / FullScale;
        if (std::fabs(v) <= (c < 3 ? translation_deadzone : rotation_deadzone))
            v = 0.;
        n[c] = v;
    }
    // Group gain: mean half-range of the present axes of the group, in device output units.
    const double divisor = path == Path::Hid ? HidDivisor : SpnavDivisor;
    double sums[2]{0., 0.};
    int counts[2]{0, 0};
    for (int c = 0; c < AxisCount; ++c) {
        const AxisCalibration& axis = cal.axes[c];
        if (axis.source == AbsentSource || axis.source < 0 || axis.source >= AxisCount)
            continue;
        const int group = c < 3 ? 0 : 1;
        sums[group] += (static_cast<double>(axis.full_neg) + static_cast<double>(axis.full_pos)) / 2. / divisor;
        ++counts[group];
    }
    const double g_t = counts[0] > 0 ? sums[0] / static_cast<double>(counts[0]) : 0.;
    const double g_r = counts[1] > 0 ? sums[1] / static_cast<double>(counts[1]) : 0.;

    Motion motion{};
    if (path == Path::Hid) {
        motion.translation = {g_t * -n[0], g_t * n[1], g_t * n[2]};
        motion.rotation    = {g_r * n[3], g_r * n[4], g_r * n[5]};
    } else {
        motion.translation = {g_t * -n[0], g_t * -n[2], g_t * n[1]};
        motion.rotation    = {g_r * n[3], g_r * -n[5], g_r * n[4]};
    }
    for (double& value : motion.translation)
        if (value == 0.)
            value = 0.; // +0.0, not -0.0
    for (double& value : motion.rotation)
        if (value == 0.)
            value = 0.; // +0.0, not -0.0
    return motion;
}
namespace {

// Mean of one raw axis over a non-empty set of samples.
double mean_of(const std::vector<Raw>& samples, int r)
{
    double sum = 0.;
    for (const Raw& sample : samples)
        sum += static_cast<double>(sample[r]);
    return sum / static_cast<double>(samples.size());
}

} // namespace

SolveResult solve(const Recording& rec)
{
    if (rec.rest.size() < static_cast<size_t>(MinRestSamples))
        return {std::nullopt, Error::NoRest, -1};

    const RestStats st = rest_stats(rec.rest);

    bool all_skipped = true;
    for (int c = 0; c < AxisCount; ++c)
        if (!rec.skipped[c])
            all_skipped = false;
    if (all_skipped)
        return {std::nullopt, Error::AllSkipped, -1};

    for (int c = 0; c < AxisCount; ++c) {
        if (rec.skipped[c])
            continue;
        for (int k = 0; k < 2; ++k) {
            const int s = 2 * c + k;
            if (rec.held[s].empty())
                return {std::nullopt, Error::NotRecorded, s};
        }
    }

    // Mean per held step; travel each canonical axis produces on each raw axis.
    std::array<std::array<double, AxisCount>, StepCount> m{};
    for (int s = 0; s < StepCount; ++s)
        for (int r = 0; r < AxisCount; ++r)
            m[s][r] = mean_of(rec.held[s], r);
    std::array<std::array<double, AxisCount>, AxisCount> travel{};
    for (int c = 0; c < AxisCount; ++c)
        for (int r = 0; r < AxisCount; ++r)
            travel[c][r] = m[2 * c][r] - m[2 * c + 1][r];

    // Normalise every canonical axis by the widest travel seen on a raw axis, so assignments are comparable.
    std::array<std::array<double, AxisCount>, AxisCount> share{};
    for (int r = 0; r < AxisCount; ++r) {
        double widest = std::max(1., 4. * st.wander[r]);
        for (int c = 0; c < AxisCount; ++c)
            if (!rec.skipped[c])
                widest = std::max(widest, std::fabs(travel[c][r]));
        for (int c = 0; c < AxisCount; ++c)
            share[c][r] = std::fabs(travel[c][r]) / widest;
    }

    // Best one-to-one assignment; a later permutation only replaces the incumbent if strictly higher.
    std::array<int, AxisCount> perm{0, 1, 2, 3, 4, 5};
    std::array<int, AxisCount> best_perm = perm;
    double best_score                    = -1.;
    do {
        double score = 0.;
        for (int c = 0; c < AxisCount; ++c)
            if (!rec.skipped[c])
                score += share[c][perm[c]];
        if (score > best_score) {
            best_score = score;
            best_perm  = perm;
        }
    } while (std::next_permutation(perm.begin(), perm.end()));
    std::array<int, AxisCount> source{};
    for (int c = 0; c < AxisCount; ++c)
        source[c] = rec.skipped[c] ? AbsentSource : best_perm[c];

    // Re-centre used raw axes whose post-release samples drifted outside the rest window.
    std::array<double, AxisCount> mean{st.mean};
    std::array<double, AxisCount> wander{st.wander};
    for (int r = 0; r < AxisCount; ++r) {
        bool used = false;
        for (int c = 0; c < AxisCount; ++c)
            if (source[c] == r)
                used = true;
        if (!used)
            continue;
        double min_a = 0., max_a = 0.;
        bool any = false, drift = false;
        for (const std::vector<Raw>& group : rec.after_release)
            for (const Raw& sample : group) {
                const double v = static_cast<double>(sample[r]);
                if (!any) {
                    min_a = max_a = v;
                    any           = true;
                }
                min_a = std::min(min_a, v);
                max_a = std::max(max_a, v);
                if (v < mean[r] - wander[r] || v > mean[r] + wander[r])
                    drift = true;
            }
        if (drift) {
            double lo = min_a, hi = max_a;
            for (const Raw& sample : rec.rest) {
                const double v = static_cast<double>(sample[r]);
                lo             = std::min(lo, v);
                hi             = std::max(hi, v);
            }
            mean[r]   = (lo + hi) / 2.;
            wander[r] = std::max(1., (hi - lo) / 2.);
        }
    }

    // Per-axis raw rest, noise width, direction and full scales.
    std::array<int, AxisCount> rest{}, w{}, full_pos{}, full_neg{};
    std::array<bool, AxisCount> reversed{};
    for (int c = 0; c < AxisCount; ++c) {
        if (rec.skipped[c])
            continue;
        const int r        = source[c];
        rest[c]            = static_cast<int>(std::lround(mean[r]));
        w[c]               = std::max(1, static_cast<int>(std::ceil(wander[r])));
        reversed[c]        = travel[c][r] < 0.;
        const int pos_step = reversed[c] ? 2 * c + 1 : 2 * c;
        const int neg_step = reversed[c] ? 2 * c : 2 * c + 1;
        int high           = rec.held[pos_step].front()[r] - rest[c];
        for (const Raw& sample : rec.held[pos_step])
            high = std::max(high, sample[r] - rest[c]);
        int low = rec.held[neg_step].front()[r] - rest[c];
        for (const Raw& sample : rec.held[neg_step])
            low = std::min(low, sample[r] - rest[c]);
        full_pos[c] = high;
        full_neg[c] = -low; // low is already relative to rest
    }

    for (int c = 0; c < AxisCount; ++c) {
        if (rec.skipped[c])
            continue;
        if (full_pos[c] < 2 * w[c] || full_neg[c] < 2 * w[c])
            return {std::nullopt, Error::NoResponse, c};
    }
    long long big = 0;
    for (int c = 0; c < AxisCount; ++c)
        if (!rec.skipped[c])
            big = std::max(big, static_cast<long long>(std::max(full_pos[c], full_neg[c])));
    for (int c = 0; c < AxisCount; ++c) {
        if (rec.skipped[c])
            continue;
        const long long weakest = std::min(full_pos[c], full_neg[c]);
        if (weakest * MaxFullRatio < big)
            return {std::nullopt, Error::NoResponse, c};
    }

    Calibration cal{};
    for (int c = 0; c < AxisCount; ++c) {
        if (rec.skipped[c])
            continue; // skipped axes keep the default AxisCalibration (AbsentSource)
        const int r = source[c];
        std::vector<double> deviations;
        deviations.reserve(rec.touch.size());
        for (const Raw& sample : rec.touch)
            deviations.push_back(std::fabs(static_cast<double>(sample[r]) - static_cast<double>(rest[c])));
        const double t = p90(std::move(deviations));
        const int cap  = std::min(full_pos[c], full_neg[c]) / 4;
        cal.axes[c]    = AxisCalibration{source[c],   reversed[c], rest[c], std::max(w[c], std::min(static_cast<int>(std::lround(t)), cap)),
                                         full_neg[c], full_pos[c]};
    }

    SolveResult result{};
    result.calibration = cal;
    return result;
}
RestStats rest_stats(const std::vector<Raw>& samples)
{
    RestStats stats{};
    if (samples.empty()) {
        stats.wander.fill(1.);
        return stats;
    }
    for (const Raw& sample : samples)
        for (int r = 0; r < AxisCount; ++r)
            stats.mean[r] += sample[r];
    for (int r = 0; r < AxisCount; ++r)
        stats.mean[r] /= static_cast<double>(samples.size());
    stats.wander.fill(0.);
    for (const Raw& sample : samples)
        for (int r = 0; r < AxisCount; ++r) {
            const double deviation = std::fabs(sample[r] - stats.mean[r]);
            stats.wander[r]        = std::max(stats.wander[r], deviation);
        }
    for (int r = 0; r < AxisCount; ++r)
        stats.wander[r] = std::max(1., stats.wander[r]);
    return stats;
}
double p90(std::vector<double> values)
{
    if (values.empty())
        return 0.;
    std::sort(values.begin(), values.end());
    size_t index = static_cast<size_t>(std::floor(0.9 * static_cast<double>(values.size() - 1)));
    if (index >= values.size())
        index = values.size() - 1;
    return values[index];
}
void Wizard::start(double now)
{
    clear();
    m_stage = Stage::Rest;
    m_t0    = now;
}

// Rest and Touch only measure; Confirm (see confirm()) accepts the measurement and moves on.
void Wizard::feed(const Raw& raw, double now)
{
    if (m_stage == Stage::Intro || m_stage == Stage::Review || m_stage == Stage::Failed)
        return;
    if (m_stage == Stage::Rest) {
        if (m_window_closed)
            return;
        m_rec.rest.push_back(raw);
        if (now - m_t0 >= RestSeconds) {
            m_window_closed = true;
            if (static_cast<int>(m_rec.rest.size()) < MinRestSamples) {
                m_stage        = Stage::Failed;
                m_result.error = Error::NoRest;
            }
        }
        return;
    }
    if (m_stage == Stage::Touch) {
        if (m_window_closed)
            return;
        if (now - m_t0 >= TouchLandingSeconds)
            m_rec.touch.push_back(raw);
        if (now - m_t0 >= TouchLandingSeconds + TouchSeconds)
            m_window_closed = true;
        return;
    }

    // Motion: offset from rest, and whether the reading is held out at all.
    const int s = m_step;
    std::array<double, AxisCount> off{};
    for (int r = 0; r < AxisCount; ++r)
        off[r] = static_cast<double>(raw[r]) - static_cast<double>(m_rest.mean[r]);
    bool out = false;
    for (int r = 0; r < AxisCount; ++r)
        if (std::fabs(off[r]) >= m_hold_threshold[r])
            out = true;

    if (m_phase == Phase::After) {
        if (!m_window_closed) {
            if (!out)
                m_rec.after_release[s].push_back(raw);
            if (now - m_t_release >= PostReleaseSeconds)
                m_window_closed = true;
        }
        if (!out) {
            m_quiet = true;
            return;
        }
        // Moving again after the cap came back to rest is a new try: it replaces the measurement.
        if (!m_quiet || !m_window_closed)
            return;
        m_rec.held[s].clear();
        m_rec.after_release[s].clear();
        m_phase = Phase::Waiting;
    }

    if (m_phase == Phase::Waiting) {
        if (!out)
            return;
        int dominant = 0;
        double best  = -1.;
        for (int r = 0; r < AxisCount; ++r) {
            const double ratio = std::fabs(off[r]) / m_hold_threshold[r];
            if (ratio > best) {
                best     = ratio;
                dominant = r;
            }
        }
        m_phase        = Phase::Held;
        m_t_hold       = now;
        m_dominant     = dominant;
        m_peak         = std::fabs(off[dominant]);
        m_steady_ref   = raw[dominant];
        m_steady_since = now;
        m_rec.held[s].push_back(raw);
        return;
    }

    // Held
    m_rec.held[s].push_back(raw);
    const int d        = m_dominant;
    const double moved = std::fabs(off[d]);
    if (moved > m_peak)
        m_peak = moved;
    const double moved_from_ref = std::fabs(static_cast<double>(raw[d]) - static_cast<double>(m_steady_ref));
    if (moved_from_ref > std::max(2., 2. * m_rest.wander[d])) {
        m_steady_ref   = raw[d];
        m_steady_since = now;
    }
    const bool released = !out || (moved <= SteadyReleaseFraction * m_peak && now - m_steady_since >= SteadyReleaseSeconds);
    if (released) {
        if (now - m_t_hold < MinHoldSeconds) {
            m_rec.held[s].clear();
            ++m_early_releases;
            m_phase = Phase::Waiting;
        } else {
            m_phase         = Phase::After;
            m_t_release     = now;
            m_window_closed = false;
            m_quiet         = false;
        }
    }
}

void Wizard::back()
{
    if (m_stage != Stage::Motion || m_step <= 0)
        return;
    int p = m_step - 1;
    if (m_rec.skipped[p / 2]) {
        m_rec.skipped[p / 2] = false;
        p                    = 2 * (p / 2);
    }
    for (int s = p; s <= m_step; ++s) {
        const int i = std::min(s, StepCount - 1);
        m_rec.held[i].clear();
        m_rec.after_release[i].clear();
    }
    m_step           = p;
    m_phase          = Phase::Waiting;
    m_window_closed  = false;
    m_quiet          = false;
    m_early_releases = 0;
}

void Wizard::skip_axis()
{
    if (m_stage != Stage::Motion)
        return;
    const int c      = m_step / 2;
    m_rec.skipped[c] = true;
    for (int k = 0; k < 2; ++k) {
        m_rec.held[2 * c + k].clear();
        m_rec.after_release[2 * c + k].clear();
    }
    m_step = 2 * c + 2;
    while (m_step < StepCount && m_rec.skipped[m_step / 2])
        ++m_step;
    m_phase          = Phase::Waiting;
    m_window_closed  = false;
    m_quiet          = false;
    m_early_releases = 0;
    if (m_step >= StepCount) {
        m_result = solve(m_rec);
        m_stage  = m_result.calibration ? Stage::Review : Stage::Failed;
    }
}

void Wizard::restart() { clear(); }
bool Wizard::can_confirm() const
{
    switch (m_stage) {
    case Stage::Rest:
    case Stage::Touch: return m_window_closed;
    case Stage::Motion: return m_phase == Phase::After && m_window_closed;
    case Stage::Intro:
    case Stage::Review:
    case Stage::Failed:
    default: return false;
    }
}

bool Wizard::confirm(double now)
{
    if (!can_confirm())
        return false;
    if (m_stage == Stage::Rest) {
        m_rest          = rest_stats(m_rec.rest);
        m_stage         = Stage::Touch;
        m_t0            = now;
        m_window_closed = false;
    } else if (m_stage == Stage::Touch) {
        for (int r = 0; r < AxisCount; ++r) {
            std::vector<double> deviations;
            deviations.reserve(m_rec.touch.size());
            for (const Raw& sample : m_rec.touch)
                deviations.push_back(std::fabs(static_cast<double>(sample[r]) - static_cast<double>(m_rest.mean[r])));
            m_hold_threshold[r] = std::max(1., std::max(2. * m_rest.wander[r], 1.5 * p90(std::move(deviations))));
        }
        m_stage          = Stage::Motion;
        m_step           = 0;
        m_phase          = Phase::Waiting;
        m_window_closed  = false;
        m_quiet          = false;
        m_early_releases = 0;
        m_window_closed  = false;
    } else {
        advance();
    }
    return true;
}
int Wizard::measured_axis() const { return m_dominant; }
double Wizard::measured_peak() const { return m_peak; }
Stage Wizard::stage() const { return m_stage; }
int Wizard::step() const { return m_step; }
bool Wizard::holding() const { return m_stage == Stage::Motion && m_phase == Phase::Held; }
int Wizard::early_releases() const { return m_early_releases; }
double Wizard::stage_progress(double now) const
{
    switch (m_stage) {
    case Stage::Rest: return std::clamp((now - m_t0) / RestSeconds, 0., 1.);
    case Stage::Touch: return std::clamp((now - m_t0) / (TouchLandingSeconds + TouchSeconds), 0., 1.);
    case Stage::Motion: return m_step / static_cast<double>(StepCount);
    case Stage::Review: return 1.;
    case Stage::Intro:
    case Stage::Failed:
    default: return 0.;
    }
}
const SolveResult& Wizard::result() const { return m_result; }
void Wizard::clear()
{
    m_stage          = Stage::Intro;
    m_phase          = Phase::Waiting;
    m_window_closed  = false;
    m_quiet          = false;
    m_step           = 0;
    m_early_releases = 0;
    m_t0             = 0.;
    m_t_hold         = 0.;
    m_t_release      = 0.;
    m_steady_since   = 0.;
    m_dominant       = 0;
    m_peak           = 0.;
    m_steady_ref     = 0;
    m_rec            = Recording{};
    m_rest           = RestStats{};
    m_hold_threshold.fill(0.);
    m_result = SolveResult{};
}

void Wizard::advance()
{
    ++m_step;
    while (m_step < StepCount && m_rec.skipped[m_step / 2])
        ++m_step;
    m_early_releases = 0;
    m_phase          = Phase::Waiting;
    m_window_closed  = false;
    m_quiet          = false;
    if (m_step >= StepCount) {
        m_result = solve(m_rec);
        m_stage  = m_result.calibration ? Stage::Review : Stage::Failed;
    }
}

}} // namespace Slic3r::SpaceMouseCalibration
