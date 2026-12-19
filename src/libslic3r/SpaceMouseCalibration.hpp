#pragma once

// Guided 3D mouse calibration: rest bias, dead zone, per-direction full scale and the device-to-canonical axis assignment.
// The procedure follows the design of SolidCraft's 3D mouse calibration (https://github.com/bherbruck/solidcraft); own implementation.

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r { namespace SpaceMouseCalibration {

// Canonical frame: X right, Y toward the user, Z down, right-handed rotations Rx, Ry, Rz. Index c = 0..5 = X, Y, Z, Rx, Ry, Rz.
// Motion steps s = 0..11: step 2c is the positive direction of c, step 2c+1 the negative one. The meaning of each sign:
// +X slide right, +Y pull toward you, +Z press down, +Rx tilt toward you (front edge down), +Ry tilt left,
// +Rz twist clockwise seen from above.
constexpr int AxisCount       = 6;
constexpr int StepCount       = 12;
constexpr int AbsentSource    = -1;
constexpr double FullScale    = 350.;           // apply() output at full deflection
constexpr double Knee         = 18.;            // soft-entry length, output units
constexpr double MaxOutput    = 2. * FullScale; // clamp for readings past full deflection
constexpr int MaxFullRatio    = 12;             // weakest full scale >= strongest / 12
constexpr double HidDivisor   = 350.;           // Mouse3DController convert_input(): value / 350
constexpr double SpnavDivisor = 100.;           // Mouse3DController convert_spnav_input(): value / 100
// Wizard timing (seconds) and counts, initial values.
constexpr double RestSeconds = 1.5, TouchLandingSeconds = 0.5, TouchSeconds = 2.5, MinHoldSeconds = 0.4, PostReleaseSeconds = 0.3,
                 SteadyReleaseSeconds = 0.5, SteadyReleaseFraction = 0.5;
constexpr int MinRestSamples = 10, EarlyReleaseHint = 3;

using Raw = std::array<int, AxisCount>; // one reading: device units, device order
enum class Path { Hid, Spnav };

struct AxisCalibration
{
    int source{AbsentSource}; // raw axis 0..5 feeding this canonical axis, or AbsentSource (skipped)
    bool reversed{false};     // raw axis moves opposite to the canonical axis
    int rest{0};              // raw value at rest
    int dead_zone{1};         // raw units from rest that read as zero, >= 1
    int full_neg{1};          // raw units from rest to full deflection BELOW rest (raw direction, not canonical)
    int full_pos{1};          // raw units from rest to full deflection ABOVE rest
};
bool operator==(const AxisCalibration& a, const AxisCalibration& b);
struct Calibration
{ std::array<AxisCalibration, AxisCount> axes; };
bool operator==(const Calibration& a, const Calibration& b);

bool is_usable(const Calibration& cal);
std::string to_string(const Calibration& cal);
std::optional<Calibration> from_string(const std::string& text);             // nullopt if malformed or !is_usable
std::array<double, AxisCount> apply(const Calibration& cal, const Raw& raw); // canonical, FullScale at full deflection

struct Motion
{ std::array<double, 3> translation{}, rotation{}; }; // what Mouse3DController queues
Motion to_motion(const Calibration& cal, const Raw& raw, Path path, double translation_deadzone, double rotation_deadzone);

struct Recording
{
    std::vector<Raw> rest, touch;                          // touch: samples after the landing delay only
    std::array<std::vector<Raw>, StepCount> held;          // samples while the motion was held
    std::array<std::vector<Raw>, StepCount> after_release; // samples after release that were not held out
    std::array<bool, AxisCount> skipped{};                 // canonical axes the user skipped
};
enum class Error { None, NoRest, NotRecorded, NoResponse, AllSkipped };
// index: step (NotRecorded) or canonical axis (NoResponse)
struct SolveResult
{
    std::optional<Calibration> calibration;
    Error error{Error::None};
    int index{-1};
};
SolveResult solve(const Recording& rec);

struct RestStats
{ std::array<double, AxisCount> mean{}, wander{}; };   // per RAW axis
RestStats rest_stats(const std::vector<Raw>& samples); // wander = max(1, max |s - mean|)
double p90(std::vector<double> values);                // sorted ascending, values[floor(0.9*(n-1))]; 0 if empty

enum class Stage { Intro, Rest, Touch, Motion, Review, Failed };
class Wizard
{
public:
    void start(double now);                // Intro -> Rest (also from Failed/Review: clears everything first)
    void feed(const Raw& raw, double now); // call every frame with the latest latched reading; measures, never advances
    void back();                           // Motion only, step > 0
    void skip_axis();                      // Motion only: skips both directions of axis step()/2
    void restart();                        // -> Intro, clears everything
    bool can_confirm() const;              // the current stage has a finished measurement that Confirm would accept
    bool confirm(double now);              // accepts it and moves on; false (and no change) when !can_confirm()
    Stage stage() const;
    int step() const;                        // 0..11, valid in Motion
    bool holding() const;                    // Motion: currently held out (for UI feedback)
    int early_releases() const;              // in the current step
    int measured_axis() const;               // Motion, can_confirm(): raw axis that moved most (0..5)
    double measured_peak() const;            // Motion, can_confirm(): its peak distance from rest, raw units
    double stage_progress(double now) const; // 0..1 for Rest/Touch; step()/StepCount in Motion; 1 in Review
    const SolveResult& result() const;       // valid in Review (calibration set) and Failed (error set)

private:
    enum class Phase { Waiting, Held, After };
    void clear();
    void advance();

    Stage m_stage{Stage::Intro};
    Phase m_phase{Phase::Waiting};
    int m_step{0};
    bool m_window_closed{false}; // Rest/Touch: the measuring time is over; After: the settling time is over
    bool m_quiet{false};         // After: the cap came back to rest, so moving again is a new try
    int m_early_releases{0};
    double m_t0{0.};     // start of the current stage
    double m_t_hold{0.}; // start of the current hold
    double m_t_release{0.};
    double m_steady_since{0.};
    int m_dominant{0}; // raw axis that started the hold
    double m_peak{0.};
    int m_steady_ref{0};
    Recording m_rec;
    RestStats m_rest;
    std::array<double, AxisCount> m_hold_threshold{};
    SolveResult m_result;
};

}} // namespace Slic3r::SpaceMouseCalibration
