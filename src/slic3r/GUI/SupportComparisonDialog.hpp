#ifndef slic3r_SupportComparisonDialog_hpp_
#define slic3r_SupportComparisonDialog_hpp_

#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include <wx/string.h>

#include "GUI_Utils.hpp"
#include "libslic3r/Support/SupportComparison.hpp"

class Button;
class Label;
class ProgressBar;
class StaticBox;
class wxBoxSizer;

namespace Slic3r { namespace GUI {

// Slices the plate with each type of support in the background, and lists what each costs as it is done.
class SupportComparisonDialog : public DPIDialog
{
public:
    // `current` is the variant the plate is set to, or none if its objects differ. `note` says what choosing one changes.
    SupportComparisonDialog(wxWindow *parent, std::unique_ptr<SupportComparison> comparison, std::vector<SupportVariant> variants,
                            std::optional<SupportVariant> current, const wxString &note);
    ~SupportComparisonDialog() override;

    // The variant to use, once ShowModal() returned wxID_OK.
    const std::optional<SupportVariant> &chosen() const { return m_chosen; }

private:
    enum Column { Time, Filament, Support, Held, Contact, ColumnCount };
    struct Row
    {
        StaticBox                          *box{ nullptr };
        Label                              *name{ nullptr };
        std::array<Label *, ColumnCount>    cells{};
        Button                             *use{ nullptr };
        std::optional<SupportVariantResult> result;
    };

    void run();
    void show_started(size_t row);
    void show_result(size_t row, const SupportVariantResult &result);
    void show_finished();
    void highlight(Row &row);
    void stop();
    void on_dpi_changed(const wxRect &suggested_rect) override;

    std::unique_ptr<SupportComparison> m_comparison;
    std::vector<SupportVariant>        m_variants;
    std::vector<Row>                   m_rows;
    Label                             *m_status{ nullptr };
    ProgressBar                       *m_progress{ nullptr };
    std::optional<SupportVariant>      m_chosen;
    // In thousandths of the bar, so the worker only reports what can be seen.
    int                                m_reported{ 0 };
    std::atomic<bool>                  m_stop{ false };
    std::thread                        m_thread;
};

}} // namespace Slic3r::GUI

#endif // slic3r_SupportComparisonDialog_hpp_
