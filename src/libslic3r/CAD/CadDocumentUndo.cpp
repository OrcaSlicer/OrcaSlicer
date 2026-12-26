#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/I18N.hpp"
#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>

namespace Slic3r {

void CadDocument::checkpoint()
{
    ++checkpoint_count;
    m_bar = rollback_index;   // an ADD still honours the bar (append_feature); everything else acts on the full history
    rollback_index = -1;
    m_undo.push_back(Snapshot{features, variables, std::nullopt, m_bar});   // snapshot the pre-mutation recipe
    m_redo_at_checkpoint = std::move(m_redo);          // any new action invalidates the redo branch
    m_redo.clear();
    if (m_group_depth > 0)
        ++m_group_steps;
    if (m_undo.size() > k_undo_cap)
        m_undo.erase(m_undo.begin());
}

void CadDocument::begin_group()
{
    if (m_group_depth++ == 0)
        m_group_steps = 0;
}

size_t CadDocument::end_group()
{
    if (m_group_depth == 0 || --m_group_depth > 0)
        return 0;
    // At the cap the oldest snapshot of the group may be gone already: what is left of it is still all that is in the stack.
    const size_t steps = std::min(m_group_steps, m_undo.size());
    for (size_t i = 1; i < steps; ++i)
        m_undo.pop_back();
    const size_t made = m_group_steps;
    m_group_steps     = 0;
    return made;
}

bool CadDocument::set_rollback(int index)
{
    const int to = index >= int(features.size()) - 1 ? -1 : index;
    if (to == rollback_index)
        return false;
    const int from = rollback_index;
    checkpoint();
    m_undo.back().bar = from;
    rollback_index = m_bar = to;
    return true;
}

void CadDocument::abandon_checkpoint()
{
    if (m_undo.empty())
        return;
    const int stood = m_undo.back().stood;
    m_undo.pop_back();
    if (m_group_depth > 0 && m_group_steps > 0)
        --m_group_steps;
    m_redo = std::move(m_redo_at_checkpoint);   // nothing happened, so what was redoable still is
    m_redo_at_checkpoint.clear();
    if (stood != rollback_index) {   // nor did the history bar move
        rollback_index = stood;
        const std::string why = error;   // the refusal's reason, which a rebuild that succeeds would clear
        const int         at  = error_feature;
        recompute();
        error         = why;
        error_feature = at;
    }
}

bool CadDocument::undo()
{
    if (m_undo.empty())
        return false;
    const std::optional<int> bar = m_undo.back().bar;
    m_redo.push_back(Snapshot{std::move(features), std::move(variables),   // current state becomes redoable
                              bar ? std::optional<int>(rollback_index) : std::nullopt});
    rollback_index = bar.value_or(-1);
    features  = std::move(m_undo.back().features);
    variables = std::move(m_undo.back().variables);
    m_undo.pop_back();
    if (m_group_depth > 0 && m_group_steps > 0)   // an edit of the group taken back is no longer one of its steps
        --m_group_steps;
    recompute();   // benign-empty (only a sketch / empty doc) is a valid undo target
    return true;
}

bool CadDocument::redo()
{
    if (m_redo.empty())
        return false;
    const std::optional<int> bar = m_redo.back().bar;
    m_undo.push_back(Snapshot{std::move(features), std::move(variables),
                              bar ? std::optional<int>(rollback_index) : std::nullopt});
    rollback_index = bar.value_or(-1);
    features  = std::move(m_redo.back().features);
    variables = std::move(m_redo.back().variables);
    m_redo.pop_back();
    if (m_group_depth > 0)   // and redone, it is one again
        ++m_group_steps;
    recompute();
    return true;
}

bool CadDocument::rollback()
{
    if (m_undo.empty())
        return false;
    features  = std::move(m_undo.back().features);
    variables = std::move(m_undo.back().variables);
    rollback_index = m_undo.back().stood;
    m_undo.pop_back();
    if (m_group_depth > 0 && m_group_steps > 0)   // the edit taken back is not one of the group's steps
        --m_group_steps;
    m_redo = std::move(m_redo_at_checkpoint);
    m_redo_at_checkpoint.clear();
    recompute();
    return true;
}

} // namespace Slic3r
