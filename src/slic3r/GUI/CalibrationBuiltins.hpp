#pragma once

#include "slic3r/GUI/CalibrationInterface.hpp"

#include <libslic3r/calib.hpp>
#include <slic3r/GUI/Operations/Outcome.hpp>
#include <string>
#include <string_view>

class wxDialog;
class wxWindow;
template<class T> class wxWeakRef;

namespace Slic3r {

class Model;

namespace GUI {

class Plater;
class CalibrationRegistry;

// The stable registry ids of Orca's built-in calibrations.
inline constexpr const char* kBuiltinCalibrationIdTemperature            = "orca.calibration.temperature";
inline constexpr const char* kBuiltinCalibrationIdMaxVolumetric          = "orca.calibration.max_volumetric";
inline constexpr const char* kBuiltinCalibrationIdPressureAdvance        = "orca.calibration.pressure_advance";
inline constexpr const char* kBuiltinCalibrationIdFlowRatio              = "orca.calibration.flow_ratio";
inline constexpr const char* kBuiltinCalibrationIdRetraction             = "orca.calibration.retraction";
inline constexpr const char* kBuiltinCalibrationIdCornering              = "orca.calibration.cornering";
inline constexpr const char* kBuiltinCalibrationIdInputShapingFrequency  = "orca.calibration.input_shaping.frequency";
inline constexpr const char* kBuiltinCalibrationIdInputShapingDamping    = "orca.calibration.input_shaping.damping";
inline constexpr const char* kBuiltinCalibrationIdVfa                    = "orca.calibration.vfa";
inline constexpr const char* kBuiltinCalibrationIdPrinterPressureAdvance = "orca.calibration.printer.pressure_advance";
inline constexpr const char* kBuiltinCalibrationIdPrinterFlowRate        = "orca.calibration.printer.flow_rate";
inline constexpr const char* kBuiltinCalibrationIdDeviceHardware         = "orca.calibration.device.hardware";
inline constexpr const char* kBuiltinCalibrationIdDeviceExtrusion        = "orca.calibration.device.extrusion";

// Shared identity and dialog mechanics for Orca's built-in desktop calibrations. Each built-in
// supplies its own preparation logic and selects its own dialog.
class BuiltinCalibration : public ProjectCalibration
{
public:
    BuiltinCalibration(std::string id, bool requires_plater);

    std::string_view id() const override { return m_id; }
    std::string_view provider() const override;
    bool open_ui(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry,
                 wxWeakRef<wxDialog>* cached_dialog) const override;

protected:
    virtual wxDialog* create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const = 0;

private:
    std::string m_id;
    bool        m_requires_plater;
};

class CalibTempTower final : public BuiltinCalibration
{
public:
    CalibTempTower();

    Ops::Outcome<Ops::Done> prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override;

protected:
    wxDialog* create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const override;
};

class CalibMaxVolSpeed final : public BuiltinCalibration
{
public:
    CalibMaxVolSpeed();

    Ops::Outcome<Ops::Done> prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override;

protected:
    wxDialog* create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const override;
};

class CalibPressureAdvanceTest final : public BuiltinCalibration
{
public:
    CalibPressureAdvanceTest();

    Ops::Outcome<Ops::Done> prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override;

protected:
    wxDialog* create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const override;
};

class CalibFlowRate final : public BuiltinCalibration
{
public:
    CalibFlowRate();

    Ops::Outcome<Ops::Done> prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override;

protected:
    wxDialog* create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const override;
};

class CalibRetraction final : public BuiltinCalibration
{
public:
    CalibRetraction();

    Ops::Outcome<Ops::Done> prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override;

protected:
    wxDialog* create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const override;
};

class CalibCornering final : public BuiltinCalibration
{
public:
    CalibCornering();

    Ops::Outcome<Ops::Done> prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override;

protected:
    wxDialog* create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const override;
};

class CalibInputShapingFreq final : public BuiltinCalibration
{
public:
    CalibInputShapingFreq();

    Ops::Outcome<Ops::Done> prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override;

protected:
    wxDialog* create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const override;
};

class CalibInputShapingDamp final : public BuiltinCalibration
{
public:
    CalibInputShapingDamp();

    Ops::Outcome<Ops::Done> prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override;

protected:
    wxDialog* create_dialog(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry) const override;
};

class CalibVFA final : public BuiltinCalibration
{
public:
    CalibVFA();

    Ops::Outcome<Ops::Done> prepare(Plater& plater, const Calib_Params& params, Ops::Prompts prompts) const override;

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
    HostedCalibrationPage* create_page(wxWindow* parent) const override;
};

class FlowRatePrinterCalibration final : public PrinterCalibration
{
public:
    std::string_view id() const override;
    std::string_view provider() const override;
    HostedCalibrationPage* create_page(wxWindow* parent) const override;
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
