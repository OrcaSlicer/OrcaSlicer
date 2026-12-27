#ifndef _OBJ_COLOR_DIALOG_H_
#define _OBJ_COLOR_DIALOG_H_

#include "GUI_Utils.hpp"
#include "libslic3r/Color.hpp"
#include <wx/panel.h>
#include <vector>
#include <string>
#include <wx/colour.h>
#include <wx/dialog.h>
#include <unordered_map>
#include <wx/sizer.h>
#include <wx/spinctrl.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/checkbox.h>
#include <wx/msgdlg.h>
class Button;
class Label;
class ComboBox;
struct ColorDistValue
{
    int   id;
    float distance;
};
class ObjColorPanel : public wxPanel
{
public:
    // BBS
    ObjColorPanel(wxWindow*                       parent,
                  std::vector<Slic3r::RGBA>&      input_colors,
                  bool                            is_single_color,
                  const std::vector<std::string>& extruder_colours,
                  std::vector<unsigned int>&      filament_ids,
                  unsigned int&                   first_extruder_id);
    void msw_rescale();
    bool is_ok();
    void update_filament_ids();
    struct ButtonState
    {
        ComboBox *bitmap_combox{nullptr};
        Button *  keep_color_btn{nullptr};
        bool      is_map{false}; // int id{0};
    };
private:
    wxBoxSizer *create_approximate_match_btn_sizer(wxWindow *parent);
    wxBoxSizer *create_add_btn_sizer(wxWindow *parent);
    wxBoxSizer *create_reset_btn_sizer(wxWindow *parent);
    wxBoxSizer *create_extruder_icon_and_rgba_sizer(wxWindow *parent, int id, const wxColour& color);
    std::string get_color_str(const wxColour &color);
    wxBoxSizer *create_result_button_sizer(wxWindow *parent, int id);
    wxBoxSizer *create_color_icon_and_rgba_sizer(wxWindow *parent, int id, const wxColour& color);
    void update_color_icon_and_rgba_sizer(int id, const wxColour &color);
    ComboBox* CreateEditorCtrl(wxWindow *parent,int id);
    void draw_table();
    void show_sizer(wxSizer *sizer, bool show);
    void redraw_part_table();
    void deal_approximate_match_btn();
    void deal_keep_color_btn(int id);
    void deal_add_btn();
    void deal_reset_btn();
    void deal_algo(char cluster_number,bool redraw_ui =false);
    void deal_default_strategy();
    int find_filament_selection_by_color(const wxColour &color) const;
    int append_new_filament_option(const wxColour &color);
    void update_keep_color_buttons();
    static bool colors_are_equal(const wxColour &lhs, const wxColour &rhs);
private:
    //view ui
    wxScrolledWindow *        m_scrolledWindow = nullptr;
    wxPanel *                 m_page_simple  = nullptr;
    wxBoxSizer *              m_sizer        = nullptr;
    wxBoxSizer *              m_sizer_simple = nullptr;
    wxTextCtrl *m_color_cluster_num_by_user_ebox{nullptr};
    wxStaticText *             m_warning_text{nullptr};
    Button *    m_quick_approximate_match_btn{nullptr};
    Button *    m_quick_add_btn{nullptr};
    Button *    m_quick_reset_btn{nullptr};
    std::vector<wxButton*> m_extruder_icon_list;
    std::vector<wxButton*> m_color_cluster_icon_list;//need modeify
    std::vector<wxStaticText*> m_color_cluster_text_list;//need modeify
    std::vector<wxSizer*> m_row_sizer_list;         // control show or not
    std::vector<ButtonState*> m_result_icon_list;
    int                       m_last_cluster_num{-1};
    const int               m_combox_width{50};
    int                     m_combox_icon_width;
    int                     m_combox_icon_height;
    wxGridSizer*            m_gridsizer = nullptr;
    wxStaticText *            m_test      = nullptr;
    //data
    char                       m_last_cluster_number{-2};
    std::vector<Slic3r::RGBA>& m_input_colors;
    int m_color_num_recommend{0};
    int m_color_cluster_num_by_algo{0};
    int m_input_colors_size{0};
    std::vector<wxColour> m_colours;//from project and show right
    std::vector<int>      m_cluster_map_filaments;//show middle
    std::vector<wxColour> m_cluster_colours;//from_algo and show left
    std::vector<wxColour> m_new_add_colors;
    //algo result
    std::vector<Slic3r::RGBA> m_cluster_colors_from_algo;
    std::vector<int>          m_cluster_labels_from_algo;
    //result
    unsigned int&              m_first_extruder_id;
    std::vector<unsigned int>& m_filament_ids;
};

class ObjColorDialog : public Slic3r::GUI::DPIDialog
{
public:
    ObjColorDialog(wxWindow*                       parent,
                   std::vector<Slic3r::RGBA>&      input_colors,
                   bool                            is_single_color,
                   const std::vector<std::string>& extruder_colours,
                   std::vector<unsigned int>&      filament_ids,
                   unsigned int&                   first_extruder_id);
    wxBoxSizer* create_btn_sizer(long flags);
    void on_dpi_changed(const wxRect &suggested_rect) override;
private:
    ObjColorPanel*  m_panel_ObjColor  = nullptr;
    std::unordered_map<int, Button *> m_button_list;
    std::vector<unsigned int>&        m_filament_ids;
    unsigned int&                     m_first_extruder_id;
};

#endif  // _WIPE_TOWER_DIALOG_H_
