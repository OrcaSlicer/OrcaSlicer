#pragma once

// Whole-export progress percentage for the 3MF save's progress dialog. The exporter reports
// progress as (stage, current, total); the stage values are the EXPORT_STAGE_* constants in
// bbs_3mf.hpp. The model stage is the long one (serializing and compressing every object), so
// it fills most of the bar. bbs_3mf.cpp keeps a static_assert pinned to the stage values this
// table assumes.

#include <algorithm>

namespace Slic3r {

// Returns the whole-export percentage (0..100) for a progress point. Monotone in the stage;
// for EXPORT_STAGE_ADD_MODELS (value 4) it is interpolated over the objects. Unknown stages
// report 0.
inline int export_stage_percent(int stage, int current, int total)
{
    // EXPORT_STAGE_OPEN_3MF .. EXPORT_STAGE_FINISH (bbs_3mf.hpp), index == stage value.
    static const int stage_percent[] = { 2, 4, 10, 12, 14, 70, 72, 76, 80, 84, 86, 88, 90, 94, 100 };
    const int stage_count = static_cast<int>(sizeof(stage_percent) / sizeof(stage_percent[0]));
    if (stage < 0 || stage >= stage_count)
        return 0;
    if (stage == 4) { // EXPORT_STAGE_ADD_MODELS: the long stage, interpolated over the objects
        const int start = stage_percent[4];
        const int end = stage_percent[5];
        if (total <= 0)
            return start;
        const int clamped_current = std::clamp(current, 0, total);
        return start + clamped_current * (end - start) / total;
    }
    return stage_percent[stage];
}

// The exporter does not report stages in numeric order (it reports EXPORT_STAGE_ADD_RELATIONS
// right before finalizing the archive), so a dialog fed the raw per-stage percentage would
// move backwards near the end. This feeds a dialog a monotone percentage.
struct ExportProgressTracker
{
    int update(int stage, int current, int total)
    {
        m_shown = std::max(m_shown, export_stage_percent(stage, current, total));
        return m_shown;
    }
    int shown_percent() const { return m_shown; }
private:
    int m_shown {0};
};

} // namespace Slic3r
