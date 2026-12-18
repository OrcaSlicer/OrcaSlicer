#ifndef _WIPE_TOWER_DIALOG_H_
#define _WIPE_TOWER_DIALOG_H_

#include <string>
#include <vector>
#include <wx/colour.h>
#include <cstddef>
#include <wx/dialog.h>
#include <wx/panel.h>
#include <wx/event.h>
#include <wx/string.h>
#include <wx/webview.h>
#include "libslic3r/FlushVolCalc.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "Widgets/SpinInput.hpp"

#include "RammingChart.hpp"

// The range the Flushing volumes dialog takes for a nozzle's flush multiplier.
inline constexpr float g_min_flush_multiplier = 0.f;
inline constexpr float g_max_flush_multiplier = 3.f;


class RammingPanel : public wxPanel {
public:
    RammingPanel(wxWindow* parent);
    RammingPanel(wxWindow* parent,const std::string& data);
    std::string get_parameters();

private:
    Chart* m_chart = nullptr;
    SpinInput* m_widget_volume = nullptr;
    SpinInput* m_widget_ramming_line_width_multiplicator = nullptr;
    SpinInput* m_widget_ramming_step_multiplicator = nullptr;
    SpinInput* m_widget_time = nullptr;
    int m_ramming_step_multiplicator;
    int m_ramming_line_width_multiplicator;
      
    void line_parameters_changed();
};


class RammingDialog : public wxDialog {
public:
    RammingDialog(wxWindow* parent,const std::string& parameters);    
    std::string get_parameters() { return m_output_data; }
private:
    RammingPanel* m_panel_ramming = nullptr;
    std::string m_output_data;
};



bool is_flush_config_modified();
// Writes the project's flushing volumes (nozzles x slots x slots in config order, every slot) and
// multipliers (one per nozzle) as the Flushing volumes dialog's OK does: the flushing button's
// warning, the selections in AppConfig and the project's modified state follow. The caller then
// schedules the background process.
void apply_flushing_volumes(const std::vector<double> &matrix, const std::vector<double> &multipliers);
void open_flushing_dialog(wxEvtHandler *parent, const wxEvent &event);

class WipingDialog : public wxDialog
{
public:
	using VolumeMatrix = std::vector<std::vector<double>>;

	WipingDialog(wxWindow* parent, const int max_flush_volume = Slic3r::g_max_flush_volume);
	static VolumeMatrix CalcFlushingVolumes(int extruder_id);
	std::vector<double> GetFlattenMatrix()const;
	std::vector<double> GetMultipliers()const;
	bool GetSubmitFlag() const { return m_submit_flag; }

private:
	static int CalcFlushingVolume(const wxColour& from_, const wxColour& to_, int min_flush_volume, int nozzle_flush_dataset);
	// CalcFlushingVolumes() for one table of the dialog, cut down to the filaments the table shows.
	VolumeMatrix CalcTableFlushingVolumes(int table) const;
	wxString BuildTableObjStr();
	wxString BuildTextObjStr(bool multi_language = true);
	void StoreFlushData(int extruder_num, const std::vector<std::vector<double>>& flush_volume_vecs, const std::vector<double>& flush_multipliers);
	// Maps the physical-only matrix shown in the table back onto the full config-indexed matrix.
	std::vector<double> ExpandToFullMatrix(const std::vector<double>& sub_matrix, int nozzle_idx) const;

	wxWebView* m_webview;
	int m_max_flush_volume;

	VolumeMatrix m_raw_matrixs;
	std::vector<double> m_flush_multipliers;
	// Config indices of the physical (non-mixed) filaments, in table order.
	std::vector<size_t> m_physical_indices;
	// Config indices of the filaments each table of the dialog shows, in table order.
	std::vector<std::vector<size_t>> m_table_indices;
	// With a configured lane_feeds the dialog has one table per toolhead that feeds several
	// filaments (or one table of all filaments when no toolhead does) and one multiplier, which
	// GetFlattenMatrix and GetMultipliers copy to every nozzle block of the config.
	bool m_shared_matrix_for_all_nozzles{ false };
	int  m_nozzle_block_count{ 1 };
	bool m_submit_flag{ false };
};

#endif  // _WIPE_TOWER_DIALOG_H_
