#pragma once

#include "slic3r/GUI/CalibrationInterface.hpp"

#include <initializer_list>
#include <libslic3r/calib.hpp>
#include <slic3r/GUI/Operations/Outcome.hpp>
#include <string>
#include <string_view>
#include <vector>

class wxDialog;
class wxWindow;
template<class T> class wxWeakRef;

namespace Slic3r {

class DynamicPrintConfig;
class Model;

namespace GUI {

class Plater;
class CalibrationRegistry;

// Shared identity, mode and dialog mechanics for Orca's built-in desktop calibrations. Each built-in
// supplies its own preparation logic and selects its own dialog.
class BuiltinCalibration : public ProjectCalibration
{
public:
    BuiltinCalibration(std::string id, std::initializer_list<CalibMode> modes, bool requires_plater);

    std::string_view id() const override { return m_id; }
    std::string_view provider() const override;
    bool supports_mode(CalibMode mode) const override;
    Calib_Params default_params(CalibMode mode, const DynamicPrintConfig& printer, bool bowden = false) const override;
    CalibParamsError check(const Calib_Params& params, const DynamicPrintConfig& printer) const override;
    bool open_ui(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry,
                 wxWeakRef<wxDialog>* cached_dialog) const override;

protected:
    virtual wxDialog* create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const = 0;

private:
    std::string            m_id;
    std::vector<CalibMode> m_modes;
    bool                   m_requires_plater;
};

class CalibTempTower final : public BuiltinCalibration
{
public:
    CalibTempTower();

    CalibrationPrepareOutcome prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override;

protected:
    wxDialog* create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const override;
};

class CalibMaxVolSpeed final : public BuiltinCalibration
{
public:
    CalibMaxVolSpeed();

    CalibrationPrepareOutcome prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override;

protected:
    wxDialog* create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const override;
};

class CalibPressureAdvanceTest final : public BuiltinCalibration
{
public:
    CalibPressureAdvanceTest();

    CalibrationPrepareOutcome prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override;

protected:
    wxDialog* create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const override;
};

class CalibFlowRate final : public BuiltinCalibration
{
public:
    CalibFlowRate();

    CalibrationPrepareOutcome prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override;

protected:
    wxDialog* create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const override;
};

class CalibRetraction final : public BuiltinCalibration
{
public:
    CalibRetraction();

    CalibrationPrepareOutcome prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override;

protected:
    wxDialog* create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const override;
};

class CalibCornering final : public BuiltinCalibration
{
public:
    CalibCornering();

    CalibrationPrepareOutcome prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override;

protected:
    wxDialog* create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const override;
};

class CalibInputShapingFreq final : public BuiltinCalibration
{
public:
    CalibInputShapingFreq();

    CalibrationPrepareOutcome prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override;

protected:
    wxDialog* create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const override;
};

class CalibInputShapingDamp final : public BuiltinCalibration
{
public:
    CalibInputShapingDamp();

    CalibrationPrepareOutcome prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override;

protected:
    wxDialog* create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const override;
};

class CalibVFA final : public BuiltinCalibration
{
public:
    CalibVFA();

    CalibrationPrepareOutcome prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override;

protected:
    wxDialog* create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const override;
};

// Orca's built-in printer-connected calibrations. Each builds the persistent page CalibrationPanel
// hosts; the page keeps printer selection, polling and result handling.
class PressureAdvancePrinterCalibration final : public PrinterCalibration
{
public:
    std::string_view id() const override;
    std::string_view provider() const override;
    CalibrationWizard* create_page(wxWindow* parent) const override;
};

class FlowRatePrinterCalibration final : public PrinterCalibration
{
public:
    std::string_view id() const override;
    std::string_view provider() const override;
    CalibrationWizard* create_page(wxWindow* parent) const override;
};

// Orca's built-in printer-connected modal calibrations. Each drives its existing device dialog.
class HardwareDeviceCalibration final : public DeviceCalibration
{
public:
    std::string_view id() const override;
    std::string_view provider() const override;
    wxDialog* create_dialog(wxWindow* parent) const override;
    void update_dialog(wxDialog& dialog, MachineObject* machine) const override;
    bool show_dialog(wxDialog& dialog, MachineObject* machine, const AmsCalibrationContext* ams) const override;
};

class ExtrusionDeviceCalibration final : public DeviceCalibration
{
public:
    std::string_view id() const override;
    std::string_view provider() const override;
    wxDialog* create_dialog(wxWindow* parent) const override;
    void update_dialog(wxDialog& dialog, MachineObject* machine) const override;
    bool show_dialog(wxDialog& dialog, MachineObject* machine, const AmsCalibrationContext* ams) const override;
};

// The built-in calibration registry: desktop wizards, hosted printer pages, then device dialogs.
CalibrationRegistry make_builtin_calibration_registry();

}} // namespace Slic3r::GUI
