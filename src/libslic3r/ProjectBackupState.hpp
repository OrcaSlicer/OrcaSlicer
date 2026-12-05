#pragma once

#include <cstddef>
#include <unordered_map>

namespace Slic3r {
// Edits outside model undo snapshots need independent save and recovery baselines.
// Accessed only on the UI thread, like the owning project's dirty state.
class ProjectBackupState
{
public:
    void changed(std::size_t project) { m_flags[project] = {true, true, ++m_revision}; }
    std::size_t revision(std::size_t project) const
    {
        const auto found = m_flags.find(project);
        return found == m_flags.end() ? 0 : found->second.revision;
    }
    bool dirty(std::size_t project, bool backup) const
    {
        const auto found = m_flags.find(project);
        return found != m_flags.end() && (backup ? found->second.backup : found->second.saved);
    }
    void clear(std::size_t project, bool backup)
    {
        const auto found = m_flags.find(project);
        if (found == m_flags.end()) return;
        (backup ? found->second.backup : found->second.saved) = false;
        // Keep the revision until disposal: an in-flight save may predate both baselines.
    }
    void forget(std::size_t project) { m_flags.erase(project); }
private:
    struct Flags { bool saved; bool backup; std::size_t revision; };
    std::unordered_map<std::size_t, Flags> m_flags;
    std::size_t m_revision {0};
};
}
