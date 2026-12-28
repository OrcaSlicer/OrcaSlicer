#pragma once

#include "ClipboardProtocol.hpp"

#include <memory>
#include <optional>
#include <utility>

namespace Slic3r {

// Keeps one local publication and the most recently decoded remote offer.
// Reading the system clipboard and applying a selection are host operations.
class ClipboardSession
{
public:
    void set_published(SelectionClipboardEntry entry)
    {
        m_published = std::move(entry);
        m_received.reset();
    }

    void observe(const std::optional<SelectionClipboardOffer>& current)
    {
        if (m_received && (!current || !(m_received->offer == *current)))
            m_received.reset();
    }

    std::shared_ptr<const SelectionClipboardSnapshot> find_published(const SelectionClipboardOffer& offer) const
    {
        return find(m_published, offer);
    }

    std::shared_ptr<const SelectionClipboardSnapshot> find_received(const SelectionClipboardOffer& offer) const
    {
        return find(m_received, offer);
    }

    void set_received(SelectionClipboardEntry entry) { m_received = std::move(entry); }

private:
    static std::shared_ptr<const SelectionClipboardSnapshot> find(
        const std::optional<SelectionClipboardEntry>& entry, const SelectionClipboardOffer& offer)
    {
        return entry && entry->offer == offer ? entry->snapshot : nullptr;
    }

    std::optional<SelectionClipboardEntry> m_published;
    std::optional<SelectionClipboardEntry> m_received;
};

} // namespace Slic3r
