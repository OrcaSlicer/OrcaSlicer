#include "GLGizmoShadowBox.hpp"

#include "GLGizmoBase.hpp"
#include "GLGizmoUtils.hpp"
#include "GLGizmosManager.hpp"
#include "slic3r/GUI/3DScene.hpp"
#include "slic3r/GUI/Camera.hpp"
#include "slic3r/GUI/GLCanvas3D.hpp"
#include "slic3r/GUI/GLModel.hpp"
#include "slic3r/GUI/GLShader.hpp"
#include "slic3r/GUI/GLToolbar.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI_ObjectList.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/IconManager.hpp"
#include "slic3r/GUI/ImGuiWrapper.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/Selection.hpp"
#include "slic3r/GUI/format.hpp"

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Color.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/NSVGUtils.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/ShadowBox.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/libslic3r.h"

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/path.hpp>
#include <glad/gl.h>
#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>
#include <wx/defs.h>
#include <wx/event.h>
#include <wx/log.h>
#include <wx/filedlg.h>
#include <wx/image.h>
#include <wx/string.h>

#include <algorithm>
#include <initializer_list>
#include <map>
#include <optional>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::GUI {

namespace {
// Larger pictures only slow the tracing down; a lamp a few centimetres across shows no more detail.
constexpr int MAX_RASTER_SIDE = 1024;
// The wall preview's longer side, in texture pixels.
constexpr size_t PREVIEW_SIDE = 512;

struct LampType
{
    ShadowBox::Shape  shape;
    ShadowBox::Target target;
};
// As the Lamp list shows them.
constexpr LampType LAMP_TYPES[] = {{ShadowBox::Shape::Box, ShadowBox::Target::Around},
                                   {ShadowBox::Shape::Box, ShadowBox::Target::Front},
                                   {ShadowBox::Shape::Plate, ShadowBox::Target::Front}};

int lamp_type(const ShadowBox::Params &p)
{
    if (p.shape == ShadowBox::Shape::Plate)
        return 2;
    return p.target == ShadowBox::Target::Around ? 0 : 1;
}

// Whether the lamp stands on the plate as it will hang on its wall, so that the plate can show what
// its light leaves there.
bool lights_scene(const ShadowBox::Params &p)
{
    return p.shape == ShadowBox::Shape::Box && p.target == ShadowBox::Target::Around && p.layout == ShadowBox::Layout::Assembled;
}

// The lamp's size against the one a new lamp starts with.
double lamp_scale(const ShadowBox::Params &p) { return p.width / ShadowBox::Params().width; }

// Each kind of lamp starts from its own proportions, at scale times the size of a new one.
void apply_lamp_type(ShadowBox::Params &p, int type, double scale)
{
    const ShadowBox::Params fresh;
    p.shape        = LAMP_TYPES[type].shape;
    p.target       = LAMP_TYPES[type].target;
    p.depth        = scale * (type == 0 ? fresh.depth : 60.);
    p.light_height = scale * (type == 0 ? fresh.light_height : type == 1 ? 15. : 50.);
    // Facing a wall, the open front would leave the middle of the picture a plain lit window.
    p.front_plate  = type == 1;
}

// A lit wall, the shadow on it, a lamp's light, and lines that only explain.
constexpr ImU32 WALL_COLOR = IM_COL32(255, 240, 205, 255), SHADE_COLOR = IM_COL32(34, 32, 38, 255),
                LIGHT_COLOR = IM_COL32(255, 205, 80, 255), RAY_COLOR = IM_COL32(150, 150, 160, 255);

// Draws a card's picture into the box at origin, in the accent colour where it shows printed plastic.
using CardIcon = void (*)(ImDrawList &draw, ImVec2 origin, ImVec2 size, ImU32 accent);

void icon_frame(ImDrawList &draw, ImVec2 o, ImVec2 s, ImU32 accent)
{
    const ImVec2 c(o.x + 0.5f * s.x, o.y + 0.5f * s.y);
    draw.AddRectFilled(o, ImVec2(o.x + s.x, o.y + s.y), WALL_COLOR, 2.f);
    for (const ImVec2 corner : {ImVec2(0.12f, 0.1f), ImVec2(0.88f, 0.1f), ImVec2(0.12f, 0.9f), ImVec2(0.88f, 0.9f)})
        draw.AddLine(c, ImVec2(o.x + corner.x * s.x, o.y + corner.y * s.y), SHADE_COLOR, 0.06f * s.y);
    draw.AddRectFilled(ImVec2(c.x - 0.16f * s.x, c.y - 0.22f * s.y), ImVec2(c.x + 0.16f * s.x, c.y + 0.22f * s.y), accent);
    draw.AddCircleFilled(c, 0.1f * s.y, LIGHT_COLOR);
}

void icon_box(ImDrawList &draw, ImVec2 o, ImVec2 s, ImU32 accent)
{
    const ImVec2 box_min(o.x + 0.06f * s.x, o.y + 0.3f * s.y), box_max(o.x + 0.36f * s.x, o.y + 0.7f * s.y);
    draw.AddLine(ImVec2(box_max.x, box_min.y), ImVec2(o.x + 0.86f * s.x, o.y + 0.04f * s.y), RAY_COLOR, 1.5f);
    draw.AddLine(box_max, ImVec2(o.x + 0.86f * s.x, o.y + 0.96f * s.y), RAY_COLOR, 1.5f);
    draw.AddRect(box_min, box_max, accent, 0.f, 0, 0.07f * s.y);
    draw.AddCircleFilled(ImVec2(0.5f * (box_min.x + box_max.x), 0.5f * (box_min.y + box_max.y)), 0.1f * s.y, LIGHT_COLOR);
    draw.AddRectFilled(ImVec2(o.x + 0.86f * s.x, o.y), ImVec2(o.x + s.x, o.y + s.y), WALL_COLOR, 2.f);
}

void icon_plate(ImDrawList &draw, ImVec2 o, ImVec2 s, ImU32 accent)
{
    const ImVec2 light(o.x + 0.1f * s.x, o.y + 0.5f * s.y);
    draw.AddLine(light, ImVec2(o.x + 0.86f * s.x, o.y + 0.04f * s.y), RAY_COLOR, 1.5f);
    draw.AddLine(light, ImVec2(o.x + 0.86f * s.x, o.y + 0.96f * s.y), RAY_COLOR, 1.5f);
    draw.AddCircleFilled(light, 0.12f * s.y, LIGHT_COLOR);
    draw.AddRectFilled(ImVec2(o.x + 0.42f * s.x, o.y + 0.18f * s.y), ImVec2(o.x + 0.48f * s.x, o.y + 0.82f * s.y), accent);
    draw.AddRectFilled(ImVec2(o.x + 0.86f * s.x, o.y), ImVec2(o.x + s.x, o.y + s.y), WALL_COLOR, 2.f);
}

void icon_flat(ImDrawList &draw, ImVec2 o, ImVec2 s, ImU32 accent)
{
    const auto piece = [&](float x0, float y0, float x1, float y1) {
        draw.AddRectFilled(ImVec2(o.x + x0 * s.x, o.y + y0 * s.y), ImVec2(o.x + x1 * s.x, o.y + y1 * s.y), accent);
    };
    piece(0.f, 0.1f, 0.34f, 1.f);
    piece(0.42f, 0.1f, 0.68f, 0.48f);
    piece(0.74f, 0.1f, 1.f, 0.48f);
    piece(0.42f, 0.62f, 0.68f, 1.f);
    piece(0.74f, 0.62f, 1.f, 1.f);
}

void icon_assembled(ImDrawList &draw, ImVec2 o, ImVec2 s, ImU32 accent)
{
    // A box seen from above its open top: the floor, and the walls around it.
    const auto at = [&](float x, float y) { return ImVec2(o.x + x * s.x, o.y + y * s.y); };
    const float line = 0.07f * s.y;
    const ImVec2 floor[] = {at(0.2f, 0.95f), at(0.66f, 0.95f), at(0.82f, 0.6f), at(0.36f, 0.6f)};
    draw.AddConvexPolyFilled(floor, 4, accent);
    draw.AddRect(at(0.2f, 0.4f), at(0.66f, 0.95f), accent, 0.f, 0, line);
    draw.AddRect(at(0.36f, 0.05f), at(0.82f, 0.6f), accent, 0.f, 0, line);
    draw.AddLine(at(0.2f, 0.4f), at(0.36f, 0.05f), accent, line);
    draw.AddLine(at(0.66f, 0.4f), at(0.82f, 0.05f), accent, line);
}

// How low a panel between left and right may reach: to limit, or to the top of a notification open over
// that part of the canvas, which is drawn over the panel and would hide its footer. Notifications are
// ImGui windows of their own, known here only by the name NotificationManager gives them.
float clear_of_notifications(float limit, float left, float right, float gap)
{
    for (const ImGuiWindow *window : ImGui::GetCurrentContext()->Windows)
        if ((window->Active || window->WasActive) && !window->Hidden && boost::starts_with(window->Name, "!!Ntfctn") &&
            window->Pos.x < right && window->Pos.x + window->Size.x > left)
            limit = std::min(limit, window->Pos.y - gap);
    return limit;
}

// ModelVolume::shadow_lamp of the parts a lamp has besides its walls, which carry the design.
constexpr const char *BACK_PLATE_PART = "back-plate";
constexpr const char *LED_HOLDER_PART = "led-holder";

ModelVolume *lamp_part(const ModelObject &mo, const std::string &mark)
{
    for (ModelVolume *volume : mo.volumes)
        if (volume->shadow_lamp == mark)
            return volume;
    return nullptr;
}

// The walls of a lamp, the part that says what the lamp was made from. None in any other object.
ModelVolume *lamp_walls(const ModelObject &mo)
{
    for (ModelVolume *volume : mo.volumes)
        if (!volume->shadow_lamp.empty() && volume->shadow_lamp != BACK_PLATE_PART && volume->shadow_lamp != LED_HOLDER_PART)
            return volume;
    return nullptr;
}

// What a real light does to the sharp picture a point of light would throw around a lamp on the wall.
// A light source millimetres across blurs each edge over source x (m - 1), where m tells how many times
// farther from the axis the wall point is than the lamp's own edge on the same ray. And the wall is
// lit less the farther from the light it is and the flatter the light meets it.
void soften(ShadowBox::GrayImage &lit, const ShadowBox::Preview &preview, double source)
{
    const size_t w = lit.width, h = lit.height;
    if (w == 0 || h == 0 || !preview.lamp.defined || preview.light_distance <= 0.)
        return;
    // Sums of all pixels above and left of each, to average any box in four reads.
    std::vector<double> sums((w + 1) * (h + 1), 0.);
    for (size_t y = 0; y < h; ++y)
        for (size_t x = 0; x < w; ++x)
            sums[(y + 1) * (w + 1) + x + 1] = double(lit.pixels[y * w + x]) + sums[y * (w + 1) + x + 1] + sums[(y + 1) * (w + 1) + x] -
                                              sums[y * (w + 1) + x];
    const Vec2d  view = preview.view.size(), half = 0.5 * preview.lamp.size(), centre = preview.lamp.center();
    const double px = double(w) / view.x(), py = double(h) / view.y(), d2 = preview.light_distance * preview.light_distance;
    std::vector<uint8_t> out(lit.pixels.size());
    for (size_t y = 0; y < h; ++y)
        for (size_t x = 0; x < w; ++x) {
            const Vec2d  at(preview.view.min.x() + (double(x) + 0.5) / px - centre.x(), preview.view.max.y() - (double(y) + 0.5) / py - centre.y());
            const double m = std::max(std::abs(at.x()) / half.x(), std::abs(at.y()) / half.y());
            double       value = lit.pixels[y * w + x];
            if (m > 1.) {
                const int rx = int(0.5 * source * (m - 1.) * px), ry = int(0.5 * source * (m - 1.) * py);
                if (rx > 0 || ry > 0) {
                    const size_t x0 = size_t(std::max(0, int(x) - rx)), x1 = std::min(w, x + size_t(rx) + 1);
                    const size_t y0 = size_t(std::max(0, int(y) - ry)), y1 = std::min(h, y + size_t(ry) + 1);
                    value = (sums[y1 * (w + 1) + x1] - sums[y0 * (w + 1) + x1] - sums[y1 * (w + 1) + x0] + sums[y0 * (w + 1) + x0]) /
                            double((x1 - x0) * (y1 - y0));
                }
                // As bright as at the lamp's edge there, and never so dark that the picture is lost.
                const double r2 = at.squaredNorm();
                value *= 0.3 + 0.7 * std::pow((d2 + r2 / (m * m)) / (d2 + r2), 1.5);
            }
            out[y * w + x] = uint8_t(std::clamp(value, 0., 255.));
        }
    lit.pixels = std::move(out);
}

// A choice shown as a picture with its name and a line about it.
struct Card
{
    const char *id;
    wxString    title;
    wxString    note;
    CardIcon    icon;
    wxString    tooltip;
};

float card_text_height(const Card &card, float width, float em)
{
    const float wrap = width - em;
    return ImGui::CalcTextSize(into_u8(card.title).c_str(), nullptr, false, wrap).y +
           ImGui::CalcTextSize(into_u8(card.note).c_str(), nullptr, false, wrap).y;
}

// True when the card is clicked. icon_height is that of its picture, twice as wide.
bool choice_card(const Card &card, bool selected, ImVec2 size, float icon_height, float em, float scale)
{
    const ImVec2 at      = ImGui::GetCursorScreenPos();
    const bool   clicked = ImGui::InvisibleButton(card.id, size);
    const bool   hovered = ImGui::IsItemHovered();
    ImDrawList  &draw    = *ImGui::GetWindowDrawList();
    const ImVec2 end(at.x + size.x, at.y + size.y);
    const ImU32  accent  = ImGui::GetColorU32(ImGuiWrapper::COL_ORCA);
    ImVec4       tint    = ImGuiWrapper::COL_ORCA;
    tint.w               = 0.18f;
    const float  round   = 0.35f * em;
    draw.AddRectFilled(at, end, selected ? ImGui::GetColorU32(tint) : ImGui::GetColorU32(hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg),
                       round);
    draw.AddRect(at, end, selected ? accent : ImGui::GetColorU32(ImGuiCol_Border), round, 0, (selected ? 2.f : 1.f) * scale);

    const ImVec2 icon(std::min(2.f * icon_height, size.x - em), icon_height);
    card.icon(draw, ImVec2(at.x + 0.5f * (size.x - icon.x), at.y + 0.5f * em), icon, accent);
    const float wrap = size.x - em;
    float       y    = at.y + icon_height + em;
    for (const auto &[text, color] : {std::pair(into_u8(card.title), ImGui::GetColorU32(ImGuiCol_Text)),
                                      std::pair(into_u8(card.note), ImGui::GetColorU32(ImGuiCol_TextDisabled))}) {
        const ImVec2 extent = ImGui::CalcTextSize(text.c_str(), nullptr, false, wrap);
        draw.AddText(nullptr, 0.f, ImVec2(at.x + 0.5f * (size.x - extent.x), y), color, text.c_str(), nullptr, wrap);
        y += extent.y;
    }
    if (hovered)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return clicked;
}
} // namespace

GLGizmoShadowBox::GLGizmoShadowBox(GLCanvas3D &parent, const std::string &icon_filename, unsigned int sprite_id)
    : GLGizmoBase(parent, icon_filename, sprite_id)
{}

bool GLGizmoShadowBox::on_init() { return true; }

std::string GLGizmoShadowBox::on_get_name() const { return _u8L("Shadow lamp"); }

bool GLGizmoShadowBox::on_is_activable() const
{
    // It makes a new object, so it opens with nothing selected as well as on a lamp or one of its parts.
    const Selection &selection = m_parent.get_selection();
    return selection.is_empty() || selection.get_object_idx() >= 0;
}

bool GLGizmoShadowBox::on_mouse(const wxMouseEvent &mouse_event)
{
    // With nothing selected the canvas closes the open gizmo as soon as the pointer moves over it. This
    // one starts with nothing selected, and its panel stands at the far edge of the canvas.
    return mouse_event.Moving() && m_parent.get_selection().is_empty();
}

void GLGizmoShadowBox::on_set_state()
{
    if (m_state == On) {
        m_new_lamp = false;
        sync_target();
    }
}

ModelObject *GLGizmoShadowBox::target_object() const
{
    if (m_target.invalid())
        return nullptr;
    for (ModelObject *mo : wxGetApp().model().objects)
        if (mo->id() == m_target)
            return mo;
    return nullptr;
}

void GLGizmoShadowBox::sync_target()
{
    // A new lamp was asked for: the one still selected is left alone until the new one is on the plate.
    if (m_new_lamp)
        return;
    const Selection &selection = m_parent.get_selection();
    const auto      &objects   = wxGetApp().model().objects;
    const int        idx       = selection.is_empty() ? -1 : selection.get_object_idx();
    // With nothing selected the lamp being edited stays: it was just made, or the click went past it.
    const ModelObject *mo    = idx >= 0 && idx < int(objects.size()) ? objects[idx] : target_object();
    const ModelVolume *walls = mo != nullptr ? lamp_walls(*mo) : nullptr;
    // The lamp's own text is read again whenever it differs from what the panel shows: another lamp
    // was selected, or an undo or redo put an earlier design back.
    if (walls != nullptr && mo->id() == m_target && walls->shadow_lamp == m_design_text)
        return;
    std::optional<ShadowBox::Design> design = walls != nullptr ? ShadowBox::design_from_text(walls->shadow_lamp) : std::nullopt;
    if (!design) {
        // Nothing of ours selected: the settings in the panel become a new design.
        m_target = ObjectID();
        m_design_text.clear();
        return;
    }
    m_target       = mo->id();
    m_design       = std::move(*design);
    m_design_text  = walls->shadow_lamp;
    m_result_valid = false;
    m_error.clear();
}

const ShadowBox::GrayImage *GLGizmoShadowBox::pixels() const
{
    const auto found = m_images.find(m_design.picture_name);
    return m_design.raster && found != m_images.end() ? &found->second : nullptr;
}

void GLGizmoShadowBox::choose_picture()
{
    const wxString wildcard = wxString::Format("%s (*.svg;*.png;*.jpg;*.jpeg;*.bmp)|*.svg;*.SVG;*.png;*.PNG;*.jpg;*.JPG;*.jpeg;*.JPEG;*.bmp;*.BMP",
                                               _L("Pictures"));
    static wxString last_dir = from_u8(wxGetApp().app_config->get_last_dir());
    wxFileDialog    dialog(wxGetApp().mainframe, _L("Choose a picture to cast"), last_dir, wxEmptyString, wildcard,
                           wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dialog.ShowModal() != wxID_OK) {
        // No new lamp after all: the panel follows the selection again.
        m_new_lamp = false;
        m_parent.set_as_dirty();
        return;
    }
    last_dir = dialog.GetDirectory();
    std::string error;
    load_picture_file(into_u8(dialog.GetPath()), error);
}

bool GLGizmoShadowBox::load_picture_file(const std::string &path, std::string &error)
{
    bool made = load_picture(path);
    if (made && m_design.picture.empty()) {
        // The panel says so itself, next to the threshold that would help.
        error = _u8L("Nothing in this picture is darker than the threshold.");
        m_parent.set_as_dirty();
        return false;
    } else if (made) {
        m_design.params.picture_width = ShadowBox::fit_picture_width(m_design.picture, m_design.params);
        rebuild();
        apply();
        made = target_object() != nullptr && !m_build_failed;
    }
    error = m_error;
    m_parent.set_as_dirty();
    return made;
}

bool GLGizmoShadowBox::load_picture(const std::string &path)
{
    m_error.clear();
    const std::string name = boost::filesystem::path(path).filename().string();
    if (boost::iends_with(path, ".svg")) {
        NSVGimage_ptr svg = nsvgParseFromFile(path);
        ShadowBox::Picture picture = svg ? ShadowBox::picture_from_svg(*svg) : ShadowBox::Picture{};
        if (picture.empty()) {
            m_error = _u8L("This SVG has no filled shapes or strokes to cast. Try another file, or export it as PNG.");
            return false;
        }
        m_design.picture      = std::move(picture);
        m_design.raster       = false;
        m_design.picture_name = name;
        return true;
    }

    wxImage image;
    // The panel tells of a file that cannot be read: wxWidgets' own message box stays shut.
    const wxLogNull no_log;
    if (!image.LoadFile(from_u8(path)) || !image.IsOk()) {
        m_error = _u8L("The picture could not be read.");
        return false;
    }
    const int side = std::max(image.GetWidth(), image.GetHeight());
    if (side > MAX_RASTER_SIDE) {
        const double k = double(MAX_RASTER_SIDE) / side;
        image.Rescale(std::max(1, int(image.GetWidth() * k)), std::max(1, int(image.GetHeight() * k)), wxIMAGE_QUALITY_HIGH);
    }
    ShadowBox::GrayImage gray;
    gray.width  = size_t(image.GetWidth());
    gray.height = size_t(image.GetHeight());
    gray.pixels.resize(gray.width * gray.height);
    const unsigned char *rgb   = image.GetData();
    const unsigned char *alpha = image.HasAlpha() ? image.GetAlpha() : nullptr;
    for (size_t i = 0; i < gray.pixels.size(); ++i) {
        const double luma = 0.299 * rgb[3 * i] + 0.587 * rgb[3 * i + 1] + 0.114 * rgb[3 * i + 2];
        // Transparent parts count as blank background.
        const double a  = alpha ? alpha[i] / 255. : 1.;
        gray.pixels[i]  = uint8_t(std::clamp(luma * a + 255. * (1. - a), 0., 255.));
    }
    m_images[name]        = std::move(gray);
    m_design.raster       = true;
    m_design.picture_name = name;
    // Kept even when nothing in it is dark enough yet, so that the threshold can be moved.
    retrace();
    return true;
}

void GLGizmoShadowBox::retrace()
{
    if (const ShadowBox::GrayImage *image = pixels(); image != nullptr)
        m_design.picture = ShadowBox::picture_from_raster(*image, uint8_t(std::clamp(m_design.threshold, 1, 254)), m_design.invert);
}

void GLGizmoShadowBox::rebuild()
{
    if (m_build_failed)
        m_error.clear();
    m_build_failed = false;
    try {
        m_result = ShadowBox::generate(m_design.picture, m_design.params);
    } catch (const std::exception &) {
        // Clipping and triangulation can give up on a degenerate outline. The object on the plate
        // stays as it was.
        m_result       = {};
        m_build_failed = true;
        m_error        = _u8L("The lamp could not be built from this picture with these settings.");
    }
    m_result_valid  = true;
    m_preview_valid = false;
}

void GLGizmoShadowBox::apply()
{
    if (m_design.picture.empty())
        return;
    if (target_object() != nullptr)
        update_target();
    else
        add_to_plate();
}

void GLGizmoShadowBox::add_to_plate()
{
    if (!m_result_valid)
        rebuild();
    if (m_result.lamp.empty())
        return;
    Plater *plater = wxGetApp().plater();
    Plater::TakeSnapshot snapshot(plater, _u8L("Add shadow lamp"));
    const TriangleMesh   lamp(m_result.lamp), base(m_result.base), holder(m_result.holder);
    // The back plate is a part of its own where it can take another colour, and so is the light's holder.
    std::vector<std::pair<const TriangleMesh *, wxString>> parts{{&lamp, _L("Shadow walls")}};
    if (!base.empty())
        parts.emplace_back(&base, _L("Back plate"));
    if (!holder.empty())
        parts.emplace_back(&holder, _L("LED holder"));
    const wxString name = m_design.picture_name.empty() ? _L("Shadow lamp") : from_u8(m_design.picture_name);
    wxGetApp().obj_list()->load_mesh_object(parts, name);

    // The parts say what they are, and the walls what the lamp was made from: that is what makes the
    // object a lamp this gizmo can go on editing, here, in a copy and in a project opened later.
    ModelObject *mo = wxGetApp().model().objects.back();
    m_design_text   = ShadowBox::design_to_text(m_design);
    size_t part     = 0;
    mo->volumes[part++]->shadow_lamp = m_design_text;
    if (!base.empty())
        mo->volumes[part++]->shadow_lamp = BACK_PLATE_PART;
    if (!holder.empty())
        mo->volumes[part++]->shadow_lamp = LED_HOLDER_PART;
    m_new_lamp = false;
    m_target   = mo->id();
    // Adding an object closes the open gizmo; this one goes on editing what it added.
    wxGetApp().CallAfter([this]() {
        GLGizmosManager &gizmos = m_parent.get_gizmos_manager();
        if (gizmos.get_current_type() != GLGizmosManager::ShadowBox && target_object() != nullptr)
            gizmos.open_gizmo(GLGizmosManager::ShadowBox);
    });
}

void GLGizmoShadowBox::update_target()
{
    ModelObject *mo = target_object();
    if (mo == nullptr) {
        m_target = ObjectID();
        return;
    }
    if (!m_result_valid)
        rebuild();
    if (m_result.lamp.empty())
        return;

    Plater     *plater  = wxGetApp().plater();
    const auto &objects = plater->model().objects;
    const int   obj_idx = int(std::find(objects.begin(), objects.end(), mo) - objects.begin());
    ModelVolume *walls = lamp_walls(*mo);
    if (walls == nullptr) {
        // No longer a lamp: its walls were split, cut or deleted.
        m_target = ObjectID();
        return;
    }

    plater->take_snapshot(_u8L("Edit shadow lamp"));
    plater->clear_before_change_mesh(obj_idx);

    // Only the parts this gizmo made are replaced: what the user added to the object stays. The back
    // plate and the light's holder come and go with the settings.
    struct Part
    {
        ModelVolume *volume;
        TriangleMesh mesh;
    };
    std::vector<Part> parts;
    bool              parts_changed = false;
    parts.push_back({walls, TriangleMesh(m_result.lamp)});
    const auto optional_part = [&](const char *mark, const indexed_triangle_set &its, const std::string &name) {
        ModelVolume *volume = lamp_part(*mo, mark);
        if (its.vertices.empty()) {
            if (volume != nullptr) {
                mo->delete_volume(size_t(std::find(mo->volumes.begin(), mo->volumes.end(), volume) - mo->volumes.begin()));
                parts_changed = true;
            }
            return;
        }
        TriangleMesh mesh(its);
        if (volume == nullptr) {
            volume              = mo->add_volume(mesh);
            volume->name        = name;
            volume->shadow_lamp = mark;
            parts_changed       = true;
        }
        parts.push_back({volume, std::move(mesh)});
    };
    optional_part(BACK_PLATE_PART, m_result.base, _u8L("Back plate"));
    optional_part(LED_HOLDER_PART, m_result.holder, _u8L("LED holder"));
    m_design_text      = ShadowBox::design_to_text(m_design);
    walls->shadow_lamp = m_design_text;

    // The object keeps its place on the plate: the parts go around the middle of the new lamp, each
    // where the lamp has it, whatever was done to it since.
    BoundingBoxf3 whole;
    for (const Part &part : parts)
        whole.merge(part.mesh.bounding_box());
    for (Part &part : parts) {
        const Vec3d centre = part.mesh.bounding_box().center();
        part.mesh.translate(-centre.cast<float>());
        ModelVolume *mv = part.volume;
        mv->set_mesh(std::move(part.mesh));
        mv->set_transformation(Geometry::Transformation());
        mv->set_offset(centre - whole.center());
        mv->calculate_convex_hull();
        mv->invalidate_convex_hull_2d();
        mv->set_new_unique_id();
    }
    mo->invalidate_bounding_box();
    mo->ensure_on_bed();

    if (parts_changed)
        wxGetApp().obj_list()->add_volumes_to_object_in_list(size_t(obj_idx));
    plater->changed_mesh(obj_idx);
    wxGetApp().obj_list()->update_item_error_icon(obj_idx, -1);
}

bool GLGizmoShadowBox::update_preview_texture()
{
    const ShadowBox::Preview &preview = m_result.preview;
    if (!m_result_valid || !preview.view.defined)
        return false;
    if (m_preview_valid)
        return true;
    const Vec2d  view = preview.view.size();
    const double k    = double(PREVIEW_SIDE) / std::max(view.x(), view.y());
    const size_t w = std::max<size_t>(1, size_t(view.x() * k)), h = std::max<size_t>(1, size_t(view.y() * k));
    ShadowBox::GrayImage lit = ShadowBox::rasterize(preview.bright, preview.view, w, h);
    // A round LED shines from about three fifths of its width.
    soften(lit, preview, 0.6 * m_design.params.led_diameter);
    // Lamp light on a wall, and the same wall in shade.
    const unsigned char   bright[3] = {255, 240, 205}, dark[3] = {34, 32, 38};
    std::vector<unsigned char> rgba(w * h * 4);
    for (size_t i = 0; i < w * h; ++i) {
        for (size_t c = 0; c < 3; ++c)
            rgba[4 * i + c] = static_cast<unsigned char>(dark[c] + (bright[c] - dark[c]) * lit.pixels[i] / 255);
        rgba[4 * i + 3] = 255;
    }
    m_preview.reset();
    m_preview_valid = m_preview.load_from_raw_data(std::move(rgba), static_cast<unsigned int>(w), static_cast<unsigned int>(h));
    return m_preview_valid;
}

void GLGizmoShadowBox::on_render()
{
    const ShadowBox::Params &p  = m_design.params;
    const ModelObject       *mo = target_object();
    if (!m_show_light || mo == nullptr || mo->instances.empty() || mo->volumes.empty() || !lights_scene(p) || !update_preview_texture())
        return;
    GLShaderProgram *textured = wxGetApp().get_shader("flat_texture");
    GLShaderProgram *flat     = wxGetApp().get_shader("flat");
    if (textured == nullptr || flat == nullptr)
        return;

    // The lamp's own frame in the object: the light's axis runs up through its middle from the bottom
    // of the back plate, and the wall is the plane the lamp stands on.
    // The walls tell where it is: the light's holder prints beside them.
    const ModelVolume   *walls  = lamp_walls(*mo);
    if (walls == nullptr)
        return;
    const BoundingBoxf3  box    = walls->mesh().transformed_bounding_box(walls->get_matrix());
    const Transform3d    lamp   = mo->instances.front()->get_matrix() *
                                  Geometry::translation_transform(Vec3d(box.center().x(), box.center().y(), box.min.z()));
    const BoundingBoxf  &view   = m_result.preview.view;
    // Just clear of the plate, which lies in the same plane.
    const float          wall_z = 0.1f;
    const Vec3f          light(0.f, 0.f, float(p.light_height));
    const Vec3f          corners[4] = {{float(view.min.x()), float(view.min.y()), wall_z},
                                       {float(view.max.x()), float(view.min.y()), wall_z},
                                       {float(view.max.x()), float(view.max.y()), wall_z},
                                       {float(view.min.x()), float(view.max.y()), wall_z}};

    GLModel::Geometry wall_data;
    wall_data.format = {GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3T2};
    // The texture's first row is the top of the view.
    const Vec2f uvs[4] = {{0.f, 1.f}, {1.f, 1.f}, {1.f, 0.f}, {0.f, 0.f}};
    for (size_t i = 0; i < 4; ++i)
        wall_data.add_vertex(corners[i], uvs[i]);
    wall_data.add_triangle(0, 1, 2);
    wall_data.add_triangle(2, 3, 0);
    GLModel wall;
    wall.init_from(std::move(wall_data));

    GLModel::Geometry rays_data;
    rays_data.format = {GLModel::Geometry::EPrimitiveType::Lines, GLModel::Geometry::EVertexLayout::P3};
    rays_data.add_vertex(light);
    for (unsigned int i = 0; i < 4; ++i) {
        rays_data.add_vertex(corners[i]);
        rays_data.add_line(0, i + 1);
    }
    GLModel rays;
    rays.init_from(std::move(rays_data));
    rays.set_color(ColorRGBA(1.f, 0.9f, 0.55f, 0.55f));
    if (!m_light_ball.is_initialized()) {
        m_light_ball.init_from(its_make_sphere(2.5, PI / 12.));
        m_light_ball.set_color(ColorRGBA(1.f, 0.85f, 0.35f, 1.f));
    }

    const Camera     &camera     = wxGetApp().plater()->get_camera();
    const Transform3d view_model = camera.get_view_matrix() * lamp;
    glsafe(::glEnable(GL_DEPTH_TEST));
    // The wall is seen from either side.
    glsafe(::glDisable(GL_CULL_FACE));
    textured->start_using();
    textured->set_uniform("view_model_matrix", view_model);
    textured->set_uniform("projection_matrix", camera.get_projection_matrix());
    glsafe(::glBindTexture(GL_TEXTURE_2D, m_preview.get_id()));
    wall.render();
    glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
    textured->stop_using();
    glsafe(::glEnable(GL_CULL_FACE));

    flat->start_using();
    flat->set_uniform("projection_matrix", camera.get_projection_matrix());
    flat->set_uniform("view_model_matrix", view_model);
    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));
    rays.render();
    glsafe(::glDisable(GL_BLEND));
    flat->set_uniform("view_model_matrix", view_model * Geometry::translation_transform(light.cast<double>()));
    m_light_ball.render();
    flat->stop_using();
}

void GLGizmoShadowBox::render_preview(float side)
{
    if (!update_preview_texture())
        return;
    const ShadowBox::Preview &preview = m_result.preview;
    const Vec2d               view    = preview.view.size();
    const float               k       = side / float(std::max(view.x(), view.y()));
    const ImVec2              size(float(view.x()) * k, float(view.y()) * k);
    const ImVec2              at      = ImGui::GetCursorScreenPos();
    const ImTextureID         texture = reinterpret_cast<ImTextureID>(static_cast<intptr_t>(m_preview.get_id()));
    // The lamp itself, hanging in the middle of its picture.
    const auto outline_lamp = [&](const ImVec2 &at, const ImVec2 &size) {
        if (!preview.lamp.defined)
            return;
        const auto on_screen = [&](const Vec2d &mm) {
            return ImVec2(at.x + float((mm.x() - preview.view.min.x()) / view.x()) * size.x,
                          at.y + float((preview.view.max.y() - mm.y()) / view.y()) * size.y);
        };
        ImGui::GetWindowDrawList()->AddRect(on_screen(Vec2d(preview.lamp.min.x(), preview.lamp.max.y())),
                                            on_screen(Vec2d(preview.lamp.max.x(), preview.lamp.min.y())), ImGui::GetColorU32(ImGuiWrapper::COL_ORCA), 0.f, 0,
                                            1.5f * m_parent.get_scale());
    };
    ImGui::Image(texture, size);
    const bool hovered = ImGui::IsItemHovered();
    outline_lamp(at, size);
    if (hovered) {
        // The same picture large enough to judge its detail.
        ImGui::BeginTooltip();
        const ImVec2 large(3.f * size.x, 3.f * size.y);
        const ImVec2 large_at = ImGui::GetCursorScreenPos();
        ImGui::Image(texture, large);
        outline_lamp(large_at, large);
        m_imgui->text(preview.lamp.defined ? _L("The wall, seen from the room. Teal outline: the lamp.") : _L("The wall, seen from the room."));
        ImGui::EndTooltip();
    }
}

void GLGizmoShadowBox::on_render_input_window(float x, float y, float bottom_limit)
{
    sync_target();

    // Laid out as the texture displacement panel is: a fixed width, pinned to the right edge of the
    // canvas so that it does not cover the lamp, a header on top, a body that scrolls as one, and a
    // footer with the button that ends the edit, which stays in sight however short the canvas is.
    y           = std::min(y, bottom_limit - m_imgui->scaled(24.f));
    float right = float(m_parent.get_canvas_size().get_width()) - m_imgui->scaled(0.5f);
    GizmoImguiSetNextWIndowPos(right, y, 0.f, 0.f, ImGuiCond_Always, 1.0f, 0.0f);
    ImGuiWrapper::push_toolbar_style(m_parent.get_scale());
    GizmoImguiBegin(get_name(), ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                                    ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar);
    if (!m_edit_icon_tried) {
        m_edit_icon_tried = true;
        const IconManager::VIcons icons = m_icons.init({resources_dir() + "/images/edit.svg"},
                                                       ImVec2(2 * GLToolbar::Default_Icons_Size, 2 * GLToolbar::Default_Icons_Size),
                                                       IconManager::RasterType::color_wite_gray);
        if (!icons.empty())
            m_edit_icon = icons.front();
    }
    const float previous_body_h = m_body_h, previous_footer_h = m_footer_h;

    ShadowBox::Params &p        = m_design.params;
    const bool         is_box   = p.shape == ShadowBox::Shape::Box;
    const bool         around   = is_box && p.target == ShadowBox::Target::Around;
    const bool         has_pic  = !m_design.picture.empty();

    const wxString light_label = is_box ? _L("Light height") : _L("Light to plate");
    const wxString depth_label = around ? _L("Wall height") : _L("Depth");
    const ImGuiStyle &style    = ImGui::GetStyle();
    const float       em       = m_imgui->scaled(1.f);
    const float       panel_w  = 22.f * em;
    const float       frame_h  = ImGui::GetFrameHeight();
    const float       gap      = style.ItemSpacing.x;
    const float       gap_s    = std::round(0.4f * em);
    // The body's rows are panel_w wide; its scrollbar, when there is one, stands beside them.
    const float       scroll_w = std::round(0.5f * em);
    const float       full_w   = panel_w + gap_s + scroll_w;
    std::vector<wxString> labels{_L("Threshold"), _L("Width"), _L("Height"), depth_label, light_label,
                                                            _L("Distance to wall"), _L("Picture width"), _L("Shift right"), _L("Shift up"),
                                                            _L("Wall thickness"), _L("Rim"), _L("Smallest detail"), _L("Ties"),
                                                            _L("Light hole"), _L("Raised picture"), _L("Joint play"), _L("Gap behind"), _L("LED size")};
    const float       label_w  = m_imgui->find_widest_text(labels) + 0.8f * em;
    const ImVec4      orca     = ImGuiWrapper::COL_ORCA;
    const ImVec4      clear(0.f, 0.f, 0.f, 0.f);
    const ImU32       col_frame = ImGui::GetColorU32(ImGuiCol_Separator);

    // A value that moves redraws the wall preview; the object on the plate follows when the edit ends.
    bool changed = false, finished = false, retraced = false;
    const auto tip = [&](const wxString &text) {
        if (!text.empty() && ImGui::IsItemHovered())
            m_imgui->tooltip(text, 20.f * em);
    };
    // A bold title, with what the section holds or does at the right end of its line when given.
    const auto heading = [&](const wxString &text, const wxString &info = {}) {
        ImGui::AlignTextToFramePadding();
        m_imgui->push_bold_font();
        m_imgui->text(text);
        m_imgui->pop_bold_font();
        if (!info.empty()) {
            const std::string note = into_u8(info);
            ImGui::SameLine(panel_w - ImGui::CalcTextSize(note.c_str()).x);
            ImGui::TextDisabled("%s", note.c_str());
        }
    };
    // Buttons joined into one control, the current one filled. The index of the one clicked, else -1.
    const auto segmented = [&](const char *id, const std::vector<std::string> &labels, int current,
                               const std::vector<wxString> &tooltips = {}) {
        int          clicked = -1;
        const ImVec2 from    = ImGui::GetCursorScreenPos();
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.f, style.ItemSpacing.y));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.f);
        for (int i = 0; i < int(labels.size()); ++i) {
            if (i > 0)
                ImGui::SameLine();
            const bool on = i == current;
            ImGui::PushStyleColor(ImGuiCol_Button, on ? orca : clear);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, on ? orca : ImVec4(orca.x, orca.y, orca.z, 0.25f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, orca);
            ImGui::PushStyleColor(ImGuiCol_Text, on ? ImVec4(1.f, 1.f, 1.f, 1.f) : style.Colors[ImGuiCol_TextDisabled]);
            if (ImGui::Button((labels[i] + id).c_str(), ImVec2(ImGui::CalcTextSize(labels[i].c_str()).x + em, frame_h)))
                clicked = i;
            ImGui::PopStyleColor(4);
            if (size_t(i) < tooltips.size())
                tip(tooltips[size_t(i)]);
        }
        ImGui::PopStyleVar(2);
        ImGui::GetWindowDrawList()->AddRect(from, ImVec2(ImGui::GetItemRectMax().x, from.y + frame_h), col_frame, style.FrameRounding);
        return clicked;
    };
    const auto segmented_width = [&](const std::vector<std::string> &labels) {
        float width = 0.f;
        for (const std::string &text : labels)
            width += ImGui::CalcTextSize(text.c_str()).x + em;
        return width;
    };
    // A label and a slider that fills the row, its value written in the track. The pencil after it, or
    // Ctrl+click on the track, turns the slider into a box to type the value in.
    const auto slider = [&](const char *id, const wxString &text, const wxString &tooltip, double &value, double lo, double hi,
                            const char *format = "%.1f mm", bool log = false) {
        const float x0 = ImGui::GetCursorPosX();
        ImGui::AlignTextToFramePadding();
        m_imgui->text(text);
        tip(tooltip);
        ImGui::SameLine();
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), x0 + label_w));
        if (m_type_request == id) {
            // Asked for a frame ago: the focus goes to the item that follows the request.
            ImGui::SetKeyboardFocusHere();
            m_type_request.clear();
            m_parent.set_as_dirty();
        }
        ImGui::SetNextItemWidth(panel_w - ImGui::GetCursorPosX() - frame_h - gap_s);
        const double before = value;
        ImGui::SliderScalar(id, ImGuiDataType_Double, &value, &lo, &hi, format,
                            ImGuiSliderFlags_AlwaysClamp | (log ? ImGuiSliderFlags_Logarithmic : 0));
        changed |= value != before;
        finished |= ImGui::IsItemDeactivatedAfterEdit();
        tip(tooltip);
        ImGui::SameLine(0.f, gap_s);
        ImGui::PushID(id);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.f);
        ImGui::PushStyleColor(ImGuiCol_Button, clear);
        const float pad   = std::max(1.f, std::round(0.14f * frame_h));
        bool        typed = false;
        if (!m_edit_icon.empty() && m_edit_icon.front()->is_valid()) {
            const IconManager::Icon &icon = *m_edit_icon.front();
            typed = m_imgui->image_button(reinterpret_cast<ImTextureID>(static_cast<intptr_t>(icon.tex_id)),
                                          ImVec2(frame_h - 2.f * pad, frame_h - 2.f * pad), icon.tl, icon.br, int(pad));
        } else
            typed = ImGui::Button("...", ImVec2(frame_h, frame_h));
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        ImGui::PopID();
        tip(_L("Type a value instead of dragging. Ctrl+click on the slider does the same."));
        if (typed) {
            m_type_request = id;
            m_parent.set_as_dirty();
        }
    };
    const auto check = [&](const wxString &text, const wxString &tooltip, bool &value) {
        if (m_imgui->bbl_checkbox(text, value))
            changed = finished = true;
        tip(tooltip);
    };
    // warning_text() does not wrap, and these are longer than the panel is wide.
    const auto warn = [&](const wxString &text, float width) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGuiWrapper::COL_WARNING);
        m_imgui->text_wrapped(text, width);
        ImGui::PopStyleColor();
    };
    const auto fit = [&]() {
        if (has_pic)
            p.picture_width = ShadowBox::fit_picture_width(m_design.picture, p);
    };

    // Header: what this is, and how much of it is on show.
    {
        ImGui::AlignTextToFramePadding();
        m_imgui->push_bold_font();
        m_imgui->text(_L("Shadow lamp"));
        m_imgui->pop_bold_font();
        const std::vector<std::string> modes{_u8L_CONTEXT("Standard", "Mode"), _u8L("Pro")};
        ImGui::SameLine(style.WindowPadding.x + full_w - segmented_width(modes));
        const int mode = segmented("##panel_mode", modes, m_more ? 1 : 0,
                                   {_L("The picture, the kind of lamp, how it prints and its size."),
                                    _L("Adds the picture's shift on the wall and the fine tuning: thicknesses, ties, joints.")});
        if (mode >= 0)
            m_more = mode == 1;
    }
    ImGui::Separator();

    // Body: as tall as what it holds, less when the footer would leave the canvas.
    const float bottom     = clear_of_notifications(bottom_limit, ImGui::GetWindowPos().x, ImGui::GetWindowPos().x + ImGui::GetWindowSize().x,
                                                    gap_s);
    const float max_body_h = std::max(8.f * em, bottom - ImGui::GetCursorScreenPos().y - m_footer_h - style.WindowPadding.y -
                                                    style.ItemSpacing.y);
    const float body_h     = m_body_h > 0.f ? std::min(m_body_h + 1.f, max_body_h) : max_body_h;
    GLGizmoUtils::push_slim_scrollbar_style(scroll_w, wxGetApp().dark_mode());
    ImGui::BeginChild("##shadow_body", ImVec2(full_w, body_h), false);

    // Picture: what the lamp casts, next to where it came from.
    if (has_pic) {
        if (!m_result_valid)
            rebuild();
        wxString shown;
        if (m_result.preview.view.defined) {
            const Vec2d view = m_result.preview.view.size();
            // TRN %1% and %2% are the width and height of the part of the wall the preview shows, in millimetres.
            shown = format_wxstr(_L("%1% x %2% mm of wall"), int(std::round(view.x())), int(std::round(view.y())));
        }
        heading(_L("Picture"), shown);
        render_preview(7.f * em);
        ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::AlignTextToFramePadding();
        m_imgui->text(from_u8(m_design.picture_name));
        if (m_imgui->button(_L("Replace picture..."), _L("Another picture for this lamp, which keeps its settings.")))
            wxGetApp().CallAfter([this]() { choose_picture(); });
        if (lights_scene(p)) {
            if (m_imgui->bbl_checkbox(_L("Light on in the scene"), m_show_light))
                m_parent.set_as_dirty();
            tip(_L("The build plate stands in for your wall: the light and the shadow are drawn around the lamp at their real size."));
        }
        ImGui::EndGroup();
    } else {
        heading(_L("Picture"));
        if (pixels() != nullptr) {
            // Read, but nothing in it casts shadow yet: the threshold below can still be moved.
            m_imgui->text(from_u8(m_design.picture_name));
            warn(_L("Nothing in this picture is darker than the threshold. Raise Threshold, or tick Invert if the drawing is light on dark."),
                 panel_w);
        } else if (m_error.empty())
            m_imgui->text_wrapped(_L("A lamp that casts your picture onto a wall as shadow. Dark parts of the picture become shadow."),
                                  panel_w);
        GLGizmoUtils::push_orca_button_style();
        if (ImGui::Button((_u8L("Choose picture...") + "##load").c_str(), ImVec2(panel_w, std::round(1.25f * frame_h))))
            wxGetApp().CallAfter([this]() { choose_picture(); });
        GLGizmoUtils::pop_orca_button_style();
        ImGui::PushStyleColor(ImGuiCol_Text, style.Colors[ImGuiCol_TextDisabled]);
        m_imgui->text_wrapped(_L("SVG, PNG, JPG or BMP. A black and white SVG works best."), panel_w);
        ImGui::PopStyleColor();
    }
    // A picture traced from pixels can be traced again while this session still has them.
    if (pixels() != nullptr) {
        double threshold = m_design.threshold;
        const bool was_changed = changed;
        changed = false;
        slider("##threshold", _L("Threshold"), _L("Pixels darker than this cast shadow."), threshold, 1., 254., "%.0f");
        retraced |= changed;
        changed = was_changed;
        m_design.threshold = int(std::round(threshold));
        if (m_imgui->bbl_checkbox(_L("Invert"), m_design.invert))
            retraced = finished = true;
        tip(_L("For a drawing that is light on a dark ground: the light parts cast the shadow."));
    }
    if (!m_error.empty())
        warn(from_u8(m_error), panel_w);

    // Lamp
    ImGui::Dummy(ImVec2(0.f, gap_s));
    heading(_L("Lamp"));
    const int   type       = lamp_type(p);
    const float third      = (panel_w - 2.f * gap) / 3.f;
    const float half       = (panel_w - gap) / 2.f;
    const Card  lamps[]    = {{"##lamp_frame", _L("Frame on the wall"), _L("shadow around it"), icon_frame,
                               _L("Hangs on the wall like a picture frame. A small LED stands in front of it, and the walls throw the "
                                  "picture onto the wall around the frame.")},
                              {"##lamp_box", _L("Box facing a wall"), _L("shadow opposite"), icon_box,
                               _L("A box with the LED inside, open towards a wall. The picture appears on that wall, larger the "
                                  "farther away it is.")},
                              {"##lamp_plate", _L("Plate before a light"), _L("a stencil"), icon_plate,
                               _L("A single flat stencil. Stand it between any small light and a wall.")}};
    const Card  layouts[]  = {{"##layout_flat", _L("Flat panels"), _L("no supports, glued together"), icon_flat,
                               _L("Every wall is printed lying down, then pushed into slots in the back plate and glued. The cleanest "
                                  "print.")},
                              {"##layout_assembled", _L("Assembled"), _L("one piece, needs supports"), icon_assembled,
                               _L("Printed as one finished piece with the walls upright. Shapes that hang in the walls need supports.")}};
    const float lamp_text  = std::max({card_text_height(lamps[0], third, em), card_text_height(lamps[1], third, em),
                                       card_text_height(lamps[2], third, em)});
    for (int i = 0; i < 3; ++i) {
        if (i > 0)
            ImGui::SameLine();
        const bool picked = choice_card(lamps[i], i == type, ImVec2(third, 4.f * em + lamp_text), 2.8f * em, em, m_parent.get_scale());
        tip(lamps[i].tooltip);
        if (picked && i != type) {
            apply_lamp_type(p, i, lamp_scale(p));
            fit();
            changed = finished = true;
        }
    }
    if (is_box) {
        ImGui::Dummy(ImVec2(0.f, gap_s));
        heading(_L("Print as"));
        const int   layout      = p.layout == ShadowBox::Layout::Flat ? 0 : 1;
        const float layout_text = std::max(card_text_height(layouts[0], half, em), card_text_height(layouts[1], half, em));
        for (int i = 0; i < 2; ++i) {
            if (i > 0)
                ImGui::SameLine();
            const bool picked = choice_card(layouts[i], i == layout, ImVec2(half, 3.5f * em + layout_text), 2.3f * em, em,
                                            m_parent.get_scale());
            tip(layouts[i].tooltip);
            if (picked && i != layout) {
                p.layout = i == 0 ? ShadowBox::Layout::Flat : ShadowBox::Layout::Assembled;
                changed = finished = true;
            }
        }
    }

    // Size: three ready sizes at the right end of the title, and each measure on a slider.
    ImGui::Dummy(ImVec2(0.f, gap_s));
    heading(_L("Size"));
    {
        // A ready size keeps the lamp's own proportions of width to height, and gives the walls and
        // the light those its kind starts with.
        const std::vector<std::string> names{_u8L("Small"), _u8L("Medium"), _u8L("Large")};
        const double                   scales[] = {0.75, 1., 1.5};
        const double                   base     = ShadowBox::Params().width;
        std::vector<wxString>          tooltips;
        int                            current  = -1;
        for (int i = 0; i < 3; ++i) {
            ShadowBox::Params at_size = p;
            apply_lamp_type(at_size, type, scales[i]);
            if (std::abs(p.width - scales[i] * base) < 1e-3 && std::abs(p.depth - at_size.depth) < 1e-3 &&
                std::abs(p.light_height - at_size.light_height) < 1e-3)
                current = i;
            // TRN %1% is the width of the lamp in millimetres.
            tooltips.emplace_back(format_wxstr(_L("%1% mm wide. Scales the whole lamp and fits the picture to it."), int(scales[i] * base)));
        }
        ImGui::SameLine(panel_w - segmented_width(names));
        if (const int picked = segmented("##size", names, current, tooltips); picked >= 0) {
            p.height *= scales[picked] * base / p.width;
            p.width   = scales[picked] * base;
            apply_lamp_type(p, type, scales[picked]);
            fit();
            changed = finished = true;
        }
    }
    slider("##width", _L("Width"), is_box ? _L("Inside width of the lamp.") : wxString(), p.width, 20., 300.);
    slider("##height", _L("Height"), is_box ? _L("Inside height of the lamp.") : wxString(), p.height, 20., 300.);
    if (is_box)
        slider("##depth", depth_label,
               around ? _L("How far the walls stand out from the back plate. Taller walls shade farther around the lamp.") :
                        _L("Length of the walls, from the bottom of the back plate to the opening."),
               p.depth, 10., 200.);
    {
        // The light of a frame stands clear of its walls, that of a box inside them: the slider keeps
        // to where moving it changes the lamp.
        const double lo = around ? p.depth + 2. : 5.;
        const double hi = is_box && !around ? std::max(lo + 1., p.depth - 1.) : std::max(300., lo + 100.);
        p.light_height  = std::clamp(p.light_height, lo, hi);
        slider("##light", light_label,
               around ? _L("From the bottom of the back plate to the light, which stands clear of the walls. Put the LED there.") :
               is_box ? _L("From the bottom of the back plate to the light, inside the box. Put the LED there.") :
                        _L("From the light to the plate."),
               p.light_height, lo, hi);
    }

    // On the wall
    ImGui::Dummy(ImVec2(0.f, gap_s));
    heading(_L("On the wall"));
    {
        const std::string fit_label = _u8L("Fit");
        ImGui::SameLine(panel_w - ImGui::CalcTextSize(fit_label.c_str()).x - 2.f * style.FramePadding.x);
        if (m_imgui->button(_L("Fit"), _L("Size the picture to what the lamp can show."))) {
            fit();
            changed = finished = true;
        }
    }
    slider("##picture_width", _L("Picture width"), _L("Width of the picture on the wall."), p.picture_width, 20., 20000., "%.0f mm", true);
    if (!around)
        slider("##wall", _L("Distance to wall"), _L("From the light to the wall the picture is cast on."), p.wall_distance, 50., 5000.,
               "%.0f mm", true);
    if (m_more) {
        slider("##offset_x", _L("Shift right"), _L("Moves the picture on the wall to the right."), p.picture_offset.x(), -1000., 1000.,
               "%.0f mm");
        slider("##offset_y", _L("Shift up"), _L("Moves the picture on the wall upwards."), p.picture_offset.y(), -1000., 1000., "%.0f mm");

        ImGui::Dummy(ImVec2(0.f, gap_s));
        heading(_L("Fine tuning"));
        {
            const std::string reset = _u8L("Reset");
            ImGui::SameLine(panel_w - ImGui::CalcTextSize(reset.c_str()).x - 2.f * style.FramePadding.x);
            if (m_imgui->button(_L("Reset"), _L("Puts the fine tuning back to what a new lamp starts with."))) {
                const ShadowBox::Params fresh;
                p.thickness       = fresh.thickness;
                p.rim             = fresh.rim;
                p.min_feature     = fresh.min_feature;
                p.tie_width       = fresh.tie_width;
                p.light_hole      = fresh.light_hole;
                p.relief          = fresh.relief;
                p.joint_clearance = fresh.joint_clearance;
                p.wall_gap        = fresh.wall_gap;
                p.led_holder      = fresh.led_holder;
                p.led_diameter    = fresh.led_diameter;
                p.hanger          = fresh.hanger;
                p.follow_rays     = fresh.follow_rays;
                p.back_plate      = fresh.back_plate;
                p.front_plate     = type == 1;
                changed = finished = true;
            }
        }
        slider("##thickness", _L("Wall thickness"), _L("Thickness of every panel."), p.thickness, 0.4, 5., "%.2f mm");
        slider("##rim", _L("Rim"),
               around ? _L("Solid strip along the foot of the walls, above the back plate.") :
                        _L("Solid border along every edge, which holds the cut-outs together."),
               p.rim, 0., 10.);
        slider("##min_feature", _L("Smallest detail"), _L("Lines thinner than this are thickened to it and narrower gaps are closed, as they would not print."),
               p.min_feature, 0., 3., "%.2f mm");
        slider("##ties", _L("Ties"), _L("Width of the bars that hold pieces which touch nothing else, 0 to leave them loose."),
               p.tie_width, 0., 3., "%.2f mm");
        if (is_box && p.back_plate) {
            slider("##hole", _L("Light hole"),
                   _L("Diameter of the hole in the middle of the back plate, for the LED or its wires. 0 for none."), p.light_hole, 0., 20.);
            if (around)
                slider("##relief", _L("Raised picture"),
                       _L("How far the middle of the picture stands out of the back plate, 0 for a plain plate."), p.relief, 0., 3.,
                       "%.2f mm");
            if (around && p.layout == ShadowBox::Layout::Flat) {
                slider("##wall_gap", _L("Gap behind"),
                       _L("How far the wall tabs come out behind the back plate as feet. It keeps the plate off the wall, with room "
                          "for the wires of the light and for the nail it hangs on. 0 for a plate flat on the wall."),
                       p.wall_gap, 0., 15.);
                m_imgui->disabled_begin(p.wall_gap < 2.);
                check(_L("Keyhole to hang it by"),
                      _L("A keyhole near the top of the back plate: the head of a nail or screw goes in and the plate drops onto it. "
                         "It needs a gap behind of 2 mm or more."),
                      p.hanger);
                m_imgui->disabled_end();
            }
            if (p.layout == ShadowBox::Layout::Flat)
                slider("##play", _L("Joint play"), _L("Room around each wall tab in its slot. More for a loose fit, less for a tight one."),
                       p.joint_clearance, 0., 0.6, "%.2f mm");
        }
        if (around && p.back_plate) {
            check(_L("LED holder"),
                  _L("A part that holds a round LED at the light's height, turned towards the wall: a tube that stands in the hole of "
                     "the back plate and takes the wires, and a cap on two thin arms for the LED. It needs a light hole of 5.1 mm "
                     "or more, and a light well above the walls."),
                  p.led_holder);
            if (p.led_holder)
                slider("##led", _L("LED size"),
                       _L("Diameter of the round LED the holder takes. 5 mm and 3 mm are the common ones. A larger one blurs the outer "
                          "part of the picture more, as the preview shows."),
                       p.led_diameter, 3., 10.);
        }
        check(_L("Cut along the light rays"),
              _L("The cut-outs slant through the walls as the light passes them, so thick walls do not narrow the light."), p.follow_rays);
        if (is_box) {
            check(_L("Back plate"), _L("The plate behind the light. A frame carries the middle of the picture on it."), p.back_plate);
            if (!around) {
                ImGui::SameLine(0.5f * panel_w);
                check(_L("Front plate"), _L("A plate for the opening, carrying the middle of the picture. It prints flat next to the box."),
                      p.front_plate);
            }
        }
    }

    if (retraced) {
        retrace();
        changed = true;
    }
    if (changed) {
        m_error.clear();
        rebuild();
    }
    if (finished && target_object() != nullptr)
        update_target();

    // The height of all the above, for the next frame's body.
    m_body_h = ImGui::GetCursorPosY() - style.ItemSpacing.y;
    ImGui::EndChild();
    GLGizmoUtils::pop_slim_scrollbar_style();

    // Footer: what is being edited, and the way out.
    ImGui::Separator();
    const float footer_top = ImGui::GetCursorScreenPos().y;
    // What would go wrong in the print stays in sight here, whatever the body is scrolled to.
    if (has_pic && m_result_valid && !m_build_failed) {
        if (m_result.loose_pieces > 0)
            warn(format_wxstr(_L_PLURAL("%1% piece touches no other material and would fall out. Turn Ties on in Pro.",
                                        "%1% pieces touch no other material and would fall out. Turn Ties on in Pro.", m_result.loose_pieces),
                              m_result.loose_pieces),
                 full_w);
    }
    {
        const ModelObject *target    = target_object();
        const std::string  primary   = target != nullptr ? _u8L("Done") : _u8L("Add to plate");
        const std::string  secondary = target != nullptr ? _u8L("New lamp") : _u8L("Close");
        const float        button_h  = std::round(1.25f * frame_h);
        const float        button_w  = std::max(ImGui::CalcTextSize(primary.c_str()).x, ImGui::CalcTextSize(secondary.c_str()).x) + 1.5f * em;
        const float        buttons   = 2.f * button_w + gap;
        const float        row_y     = ImGui::GetCursorPosY();
        if (target != nullptr) {
            ImGui::SetCursorPosY(row_y + 0.5f * (button_h - ImGui::GetTextLineHeight()));
            ImGui::PushClipRect(ImGui::GetCursorScreenPos(),
                                ImVec2(ImGui::GetCursorScreenPos().x + full_w - buttons - gap, footer_top + 100.f * em), true);
            ImGui::TextDisabled("%s", into_u8(format_wxstr(_L("Editing %1%"), from_u8(target->name))).c_str());
            ImGui::PopClipRect();
            ImGui::SameLine();
        }
        ImGui::SetCursorPos(ImVec2(style.WindowPadding.x + full_w - buttons, row_y));
        if (ImGui::Button((secondary + "##secondary").c_str(), ImVec2(button_w, button_h))) {
            if (target != nullptr) {
                // This lamp stays as it is, and the settings in the panel start another.
                m_new_lamp = true;
                m_target   = ObjectID();
                wxGetApp().CallAfter([this]() { choose_picture(); });
            } else
                m_parent.reset_all_gizmos();
        }
        tip(target != nullptr ? _L("Keeps this lamp and starts another from a new picture, with the same settings.") : wxString());
        ImGui::SameLine();
        GLGizmoUtils::push_orca_button_style();
        m_imgui->push_bold_font();
        m_imgui->disabled_begin(target == nullptr && !has_pic);
        if (ImGui::Button((primary + "##primary").c_str(), ImVec2(button_w, button_h))) {
            if (target != nullptr)
                m_parent.reset_all_gizmos();
            else
                add_to_plate();
        }
        m_imgui->disabled_end();
        m_imgui->pop_bold_font();
        GLGizmoUtils::pop_orca_button_style();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            m_imgui->tooltip(target != nullptr ? _L("Closes the panel. Select the lamp and open this tool again to go on editing it, in a "
                                                    "saved project too.") :
                             has_pic           ? _L("Puts the lamp on the plate.") : _L("Choose a picture first."),
                             20.f * em);
    }
    m_footer_h = ImGui::GetCursorScreenPos().y - footer_top;
    // The body is sized from last frame's heights: once they move, one more frame settles the panel.
    if (std::abs(m_body_h - previous_body_h) > 0.5f || std::abs(m_footer_h - previous_footer_h) > 0.5f)
        m_parent.request_extra_frame();

    GizmoImguiEnd();
    ImGuiWrapper::pop_toolbar_style();
}

} // namespace Slic3r::GUI
