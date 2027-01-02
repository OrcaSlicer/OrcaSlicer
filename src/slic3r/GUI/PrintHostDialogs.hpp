#ifndef slic3r_PrintHostSendDialog_hpp_
#define slic3r_PrintHostSendDialog_hpp_

#include <atomic>
#include <functional>
#include <map>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <boost/cstdint.hpp>
#include <boost/filesystem/path.hpp>

#include <wx/choice.h>
#include <wx/colour.h>
#include <wx/panel.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/event.h>
#include <wx/dialog.h>
#include <wx/gdicmn.h>

#include "GUI_Utils.hpp"
#include "MsgDialog.hpp"
#include "../Utils/PrintHost.hpp"
#include "../Utils/Flashforge.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/ProjectTask.hpp"
class wxButton;
class wxTextCtrl;
class wxComboBox;
class ComboBox;
class wxDataViewListCtrl;
class wxFlexGridSizer;
class wxStaticBox;
class wxStaticText;
class wxWrapSizer;
class CheckBox;

namespace Slic3r { namespace GUI { class BitmapComboBox; } }
namespace Slic3r { struct ElegooCanvasTray; }

namespace Slic3r {

struct CrealityPrinterInfo;

namespace GUI {

class PrintHostSendDialog : public GUI::MsgDialog
{
public:
    PrintHostSendDialog(const boost::filesystem::path &path, PrintHostPostUploadActions post_actions, const wxArrayString& groups, const wxArrayString& storage_paths, const wxArrayString& storage_names, bool switch_to_device_tab);
    virtual ~PrintHostSendDialog() {}
    boost::filesystem::path filename() const;
    PrintHostPostUploadAction post_action() const;
    std::string group() const;
    std::string storage() const;
    bool switch_to_device_tab() const {return m_switch_to_device_tab;}

    virtual void EndModal(int ret) override;
    virtual void init();
    virtual std::map<std::string, std::string> extendedInfo() const { return {}; }

protected:
    wxTextCtrl *txt_filename;
    wxComboBox *combo_groups;
    wxComboBox* combo_storage;
    PrintHostPostUploadAction post_upload_action;
    wxString    m_valid_suffix;
    wxString    m_preselected_storage;
    wxArrayString m_paths;
    bool m_switch_to_device_tab;

    boost::filesystem::path m_path;
    PrintHostPostUploadActions m_post_actions;
    wxArrayString m_storage_names;
};


class PrintHostQueueDialog : public DPIDialog
{
public:
    class Event : public wxEvent
    {
    public:
        size_t job_id;
        int progress = 0;    // in percent
        wxString tag;
        wxString status;

        Event(wxEventType eventType, int winid, size_t job_id);
        Event(wxEventType eventType, int winid, size_t job_id, int progress);
        Event(wxEventType eventType, int winid, size_t job_id, wxString error);
        Event(wxEventType eventType, int winid, size_t job_id, wxString tag, wxString status);

        virtual wxEvent *Clone() const;
    };


    PrintHostQueueDialog(wxWindow *parent);

    // Adds the row and notification of a job sent to `host` as `upload_path`; `size` is the source file's size in
    // bytes, if it could be read. UI thread.
    void append_job(const std::string &host, const boost::filesystem::path &upload_path, std::optional<boost::uintmax_t> size);
    void get_active_jobs(std::vector<std::pair<std::string, std::string>>& ret);

    // A row as the list shows it, for readers outside the dialog (MCP's get_state.uploads).
    struct JobInfo
    {
        std::string state; // queued, uploading, error, cancelling, cancelled or completed
        int         progress = 0;
        std::string host;
        std::string filename;
        std::string error;
    };
    size_t  job_count() const;
    JobInfo job_info(size_t row) const;

    virtual bool Show(bool show = true) override
    {
        if(!show)
            save_user_data(UDT_SIZE | UDT_POSITION | UDT_COLS);
        return DPIDialog::Show(show);
    }
protected:
    void on_dpi_changed(const wxRect &suggested_rect) override;
    void on_sys_color_changed() override;

private:
    enum Column {
        COL_ID,
        COL_PROGRESS,
        COL_STATUS,
        COL_HOST,
        COL_SIZE,
        COL_FILENAME,
        COL_ERRORMSG
    };

    enum JobState {
        ST_NEW,
        ST_PROGRESS,
        ST_ERROR,
        ST_CANCELLING,
        ST_CANCELLED,
        ST_COMPLETED,
    };

    enum { HEIGHT = 60, WIDTH = 30, SPACING = 5 };

    enum UserDataType{
        UDT_SIZE = 1,
        UDT_POSITION = 2,
        UDT_COLS = 4
    };

    wxButton *btn_cancel;
    wxButton *btn_error;
    wxDataViewListCtrl *job_list;
    // Note: EventGuard prevents delivery of progress evts to a freed PrintHostQueueDialog
    EventGuard on_progress_evt;
    EventGuard on_error_evt;
    EventGuard on_cancel_evt;
    EventGuard on_info_evt;

    JobState get_state(int idx);
    void set_state(int idx, JobState);
    void on_list_select();
    void on_progress(Event&);
    void on_error(Event&);
    void on_cancel(Event&);
    void on_info(Event&);
    // This vector keep adress and filename of uploads. It is used when checking for running uploads during exit.
    std::vector<std::pair<std::string, std::string>> upload_names;
    void save_user_data(int);
    bool load_user_data(int, std::vector<int>&);
};

class MaterialItem;
class ElegooTrayPopup;

class ElegooPrintHostSendDialog : public PrintHostSendDialog
{
public:
    ElegooPrintHostSendDialog(const boost::filesystem::path& path,
                              PrintHostPostUploadActions     post_actions,
                              const wxArrayString&           groups,
                              const wxArrayString&           storage_paths,
                              const wxArrayString&           storage_names,
                              bool                           switch_to_device_tab);

    ~ElegooPrintHostSendDialog() override;

    virtual void EndModal(int ret) override;
    int          timeLapse() const { return m_timeLapse; }
    int          heatedBedLeveling() const { return m_heatedBedLeveling; }
    BedType      bedType() const { return m_BedType; }

    virtual void                               init() override;
    virtual std::map<std::string, std::string> extendedInfo() const override;

    // A loaded tray of a CANVAS unit, as the send dialog offers it.
    struct CanvasTray
    {
        int      canvas_id = 0;
        int      tray_id   = 0;
        wxColour color;
        wxString type;
    };

private:
    BedType appBedType() const;
    void    refresh();
    void    choose_tray(int filament, int tray);
    // The parts of the send dialog of a Centauri Carbon, laid out like the send dialog of the Bambu printers.
    void add_canvas_header(wxBoxSizer* parent);
    void add_printer_row(wxBoxSizer* parent);
    void add_filament_mapping(wxBoxSizer* parent);
    void add_canvas_options(wxBoxSizer* parent);
    // A row with an on / off switch, as the options of the Bambu send dialog.
    void add_toggle_row(wxBoxSizer* parent, const wxString& title, bool value, std::function<void(bool)> on_change);
    // Finds the Centauri Carbons of the network, in the background, and lists them in the printer choice.
    void start_discovery();
    void update_upload_button();
    std::string selected_printer() const;
    // Shows the CANVAS trays of the printer at `host`, or hides the filament mapping when it has none.
    void load_trays(const std::string& host);
    void apply_trays(const std::vector<ElegooCanvasTray>& trays);

    const char* CONFIG_KEY_UPLOADANDPRINT    = "elegoolink_upload_and_print";
    const char* CONFIG_KEY_TIMELAPSE         = "elegoolink_timelapse";
    const char* CONFIG_KEY_HEATEDBEDLEVELING = "elegoolink_heated_bed_leveling";
    const char* CONFIG_KEY_BEDTYPE           = "elegoolink_bed_type";

private:
    wxStaticText* warning_text{nullptr};
    wxBoxSizer*   uploadandprint_sizer{nullptr};

    int     m_timeLapse;
    int     m_heatedBedLeveling;
    BedType m_BedType;

    std::vector<CanvasTray>    m_trays;          // the loaded CANVAS trays the printer reported
    std::vector<MaterialItem*> m_material_items; // one tile per filament of the plate
    std::vector<int>           m_filament_ids;   // per tile, the number of the filament in the project
    std::vector<wxColour>      m_project_colors; // per tile, the color of its filament
    std::vector<wxString>      m_project_types;  // per tile, the type of its filament
    std::vector<int>           m_choices;        // per tile, the index in m_trays of its tray
    int                        m_picking{0};     // the tile whose tray the popup is choosing
    ElegooTrayPopup*           m_tray_popup{nullptr};
    wxPanel*                   m_filament_panel{nullptr};

    wxChoice*                          m_printer_choice{nullptr};
    std::vector<std::string>           m_printer_hosts;     // the host of each entry of the printer choice
    std::string                        m_configured_host;   // the printer of the printer settings
    std::shared_ptr<std::atomic<bool>> m_alive{std::make_shared<std::atomic<bool>>(true)};
};

class CrealityPrintHostSendDialog : public PrintHostSendDialog
{
public:
    CrealityPrintHostSendDialog(const boost::filesystem::path& path,
                                PrintHostPostUploadActions     post_actions,
                                const wxArrayString&           groups,
                                const wxArrayString&           storage_paths,
                                const wxArrayString&           storage_names,
                                bool                           switch_to_device_tab,
                                PrintHost*                     printhost);
    ~CrealityPrintHostSendDialog() override;

    virtual void                               init() override;
    virtual std::map<std::string, std::string> extendedInfo() const override;

protected:
    void on_dpi_changed(const wxRect& suggested_rect) override;

private:
    static constexpr const char* CONFIG_KEY_ENABLESELFTEST = "crealityprint_enable_self_test";

    void show_printer(const CrealityPrinterInfo& info);
    void show_read_failure(const wxString& message);
    void end_read();
    void fit_content();
    void add_printer_box(const CrealityPrinterInfo& info);

    bool        m_enableSelfTest;
    PrintHost*  m_printhost;
    wxStaticText* m_status_label{nullptr};
    wxStaticBox*  m_printer_box{nullptr};
    wxStaticText* m_notice{nullptr};
    std::shared_ptr<std::atomic<bool>> m_alive{std::make_shared<std::atomic<bool>>(true)};

    struct SlotInfo {
        std::string tool_id;   // e.g. "T1A"
        std::string type;      // e.g. "PLA"
        std::string color;     // e.g. "#ffffff"
        int         box_id;
        int         material_id;
    };
    std::vector<SlotInfo>   m_printer_slots;
    std::vector<BitmapComboBox*> m_slot_combos; // one per gcode filament
};

class FlashforgePrintHostSendDialog : public PrintHostSendDialog
{
public:
    FlashforgePrintHostSendDialog(const boost::filesystem::path&  path,
                                  PrintHostPostUploadActions      post_actions,
                                  const wxArrayString&            groups,
                                  const wxArrayString&            storage_paths,
                                  const wxArrayString&            storage_names,
                                  bool                            switch_to_device_tab,
                                  const Slic3r::Flashforge*       host,
                                  bool                            supports_material_station,
                                  std::vector<Slic3r::FlashforgeMaterialSlot> slots,
                                  const std::vector<FilamentInfo>& project_filaments,
                                  bool                            manual_filament_change);

    virtual void init() override;
    virtual void EndModal(int ret) override;
    virtual std::map<std::string, std::string> extendedInfo() const override;

private:
    struct MappingRow {
        int       tool_id {-1};
        wxWindow* card {nullptr};
    };

    void load_slots();
    bool ensure_slots_loaded(bool force_reload = false);
    void rebuild_mapping_rows();
    void auto_assign_mappings();
    void refresh_mapping_card(MappingRow& row);
    void sync_mapping_section_visibility();
    const Slic3r::FlashforgeMaterialSlot* find_slot_by_id(const std::string& slot_id_text) const;
    const FilamentInfo* find_filament_by_tool_id(int tool_id) const;
    bool slot_matches_filament(const Slic3r::FlashforgeMaterialSlot& slot, const FilamentInfo& filament) const;
    bool validate_before_close();
    std::string normalize_material(const std::string& material) const;
    wxColour to_wx_colour(const std::string& color) const;

private:
    const Slic3r::Flashforge*        m_host {nullptr};
    std::vector<FilamentInfo>        m_project_filaments;
    std::vector<Slic3r::FlashforgeMaterialSlot> m_slots;
    std::vector<MappingRow>          m_mapping_rows;
    wxBoxSizer*                      m_flashforge_options_sizer {nullptr};
    wxBoxSizer*                      m_mapping_section_sizer {nullptr};
    wxWrapSizer*                     m_mapping_wrap_sizer {nullptr};
    wxStaticText*                    m_status_text {nullptr};
    ::CheckBox*                      m_checkbox_leveling {nullptr};
    ::CheckBox*                      m_checkbox_timelapse {nullptr};
    ::CheckBox*                      m_checkbox_ifs {nullptr};
    bool                             m_flow_calibration {false};
    bool                             m_leveling_before_print {true};
    bool                             m_time_lapse_video {false};
    bool                             m_use_material_station {false};
    bool                             m_supports_material_station {false};
    bool                             m_slots_loaded {false};
    bool                             m_manual_filament_change {false};

    const char* CONFIG_KEY_LEVELING  = "flashforge_leveling_before_print";
    const char* CONFIG_KEY_TIMELAPSE = "flashforge_timelapse_video";
    const char* CONFIG_KEY_IFS       = "flashforge_use_material_station";
};

wxDECLARE_EVENT(EVT_PRINTHOST_PROGRESS, PrintHostQueueDialog::Event);
wxDECLARE_EVENT(EVT_PRINTHOST_ERROR, PrintHostQueueDialog::Event);
wxDECLARE_EVENT(EVT_PRINTHOST_CANCEL, PrintHostQueueDialog::Event);
wxDECLARE_EVENT(EVT_PRINTHOST_INFO, PrintHostQueueDialog::Event);
}}

#endif
