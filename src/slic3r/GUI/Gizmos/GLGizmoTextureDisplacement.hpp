#ifndef slic3r_GLGizmoTextureDisplacement_hpp_
#define slic3r_GLGizmoTextureDisplacement_hpp_

#include <wx/weakref.h>
#include "slic3r/GUI/ImGuiPanelHost.hpp"
#include "GLGizmoPainterBase.hpp"
#include "libslic3r/TextureBake/TextureBakeDebug.hpp"
#include "libslic3r/ChromaDiagnostics.hpp"
#include "libslic3r/ChromaStack.hpp"
#include "libslic3r/TextureDisplacement.hpp"
#include "slic3r/GUI/AnimatedTexture.hpp"
#include "slic3r/GUI/GLModel.hpp"
#include "slic3r/GUI/GLTexture.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/IconManager.hpp"
#include "slic3r/GUI/Jobs/ChromaStackJob.hpp"
#include "slic3r/GUI/Jobs/TextureDisplacementPreviewJob.hpp"
#include "slic3r/GUI/TextureLibrary.hpp"

#include <Eigen/Core>
#include <array>
#include <atomic>
#include "libslic3r/Color.hpp"
#include "libslic3r/ObjectID.hpp"
#include <cstddef>
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "admesh/stl.h"
#include <cstdint>
#include <functional>
#include "libslic3r/Point.hpp"
#include <imgui.h>
#include <map>
#include <future>
#include <memory>
#include <optional>
#include "slic3r/GUI/Gizmos/GLGizmoBase.hpp"
#include <string>
#include <vector>
#include <utility>
#include <wx/event.h>
#include <wx/string.h>

namespace Slic3r::GUI {

class TextureProjectorFrame;
class ChromaCompareFrame;
struct ChromaStartChoices;
// What the frame gallery comes back with: the frame, the two dimensions it was shown beside, and
// the outline file if the user asked for one. Declared rather than included, so a panel that only
// hands the answer on does not drag the whole asset gallery into every file that sees this class.
struct ChromaFramePick;

// Paint-style gizmo that assigns one or more texture-displacement "layers" (see
// libslic3r/TextureDisplacement.hpp) to painted areas of a model, and can bake the result into
// real mesh geometry. See the project plan for the overall architecture; in short:
//  - each layer owns its own independent paint mask (ModelVolume::texture_displacement_facets),
//    reusing the same TriangleSelector/FacetsAnnotation machinery as every other paint gizmo -
//    only one layer is "active" (paintable) at a time, selected in the panel below;
//  - "Bake" runs build_texture_displacement() in a background job and commits the result exactly
//    like the Emboss/SVG "project on surface" gizmo does.
class GLGizmoTextureDisplacement : public GLGizmoPainterBase
{
public:
    GLGizmoTextureDisplacement(GLCanvas3D& parent, const std::string& icon_filename, unsigned int sprite_id);

    // The whole of mesh preparation - remesh, carry the paint across, refine where the texture bends -
    // as one pure function over plain data: no ModelVolume, no Model, no GUI, no undo. That is what lets
    // TextureDisplacementPrepareJob run it on the job worker instead of on the UI thread, where CGAL's
    // remesher and a several-hundred-thousand-triangle refinement together freeze the window for tens
    // of seconds with nothing to look at and no way to cancel.
    //
    // `progress` is called with 0..100 and aborts the run when it returns false; an aborted run reports
    // an empty result. An empty result is also how "nothing needed doing" is reported - see
    // TextureDisplacementPrepareResult.
    static TextureDisplacementPrepareResult prepare_mesh(const indexed_triangle_set                  &base,
                                                         const TextureDisplacementFacetsData         &masks,
                                                         const std::vector<TextureDisplacementLayer> &layers,
                                                         // `base`'s own UV channel, when it has one
                                                         // (ModelVolume::texture_uv). Resampled onto
                                                         // the result and reported back in it, and fed
                                                         // to the samplers so a ModelUV layer drives
                                                         // the refinement through its own layout.
                                                         const std::vector<Vec2f>                    &model_uv,
                                                         // `base`'s coordinates -> the frame the bake
                                                         // samples the texture in, so the refinement
                                                         // follows the texture the bake will apply.
                                                         // Only the sampling moves into it: the mesh,
                                                         // and every length in `params`, stay in
                                                         // `base`'s own coordinates. Identity samples
                                                         // there as well.
                                                         const Transform3d                           &texture_frame,
                                                         const TextureDisplacementPrepareParams      &params,
                                                         const TextureColorSettings                  &color_settings,
                                                         const DisplacementProgressFn                &progress,
                                                         // Optional step capture: receives the mesh
                                                         // after the remesh and after the refinement,
                                                         // so a debug run can show the whole recipe.
                                                         BakeStageRecorder                           *debug = nullptr);
    // The volume's eight texture-displacement masks, gathered into the array every pure function here
    // (and every job input) takes.
    static TextureDisplacementFacetsData facets_data_of(const ModelVolume &mv);

    using PaletteEntry = PrintableColor;

    // One colour mixes are meant to reach: a bin of the textures' colour histogram, in CIELAB, and how
    // much of the image it covers.
    struct MixTarget
    {
        Vec3f lab    = Vec3f::Zero();
        float weight = 0.f;
    };

    // The colours worth mixing for: those of the colouring layers in `layers` whose image is not made of
    // flat colours (TextureDetail::flat_colors - those print in single filaments only, so no mix could
    // serve them). The layers weigh the same and, before only the heaviest bins are kept (which is what
    // bounds rank_mixes()), together 1. Read from the image as imported, as analyze_texture_detail()
    // does, so the Smoothing slider does not move the palette around.
    static std::vector<MixTarget> mix_targets(const std::vector<TextureDisplacementLayer> &layers);

    // Mixes of pairs of `filaments`, best first and at most `limit` of them. Each is the one that most
    // improves the match to `targets` given those ranked before it, counted only where it beats the
    // nearest single filament by the quantizer's prefer-pure margin - which is where the quantizer will
    // actually pick it. Stops early once another mix would make no noticeable difference, so a texture
    // the filaments already cover gets few mixes or none.
    //
    // Ratios are the short-cycle ones (k/d for d up to 6): the slicer interleaves a mix layer by layer,
    // and a long cycle prints as visible bands rather than as a colour. A mix's `rgb` is the colour its
    // mixed filament slot will show (blend_color_multi(), as the sidebar computes it), so the match, the
    // preview and the slot all agree on what the mix looks like.
    static std::vector<PaletteEntry> rank_mixes(const std::vector<ColorRGBA> &filaments,
                                                const std::vector<MixTarget> &targets, int limit);

    // The first `count` mixes of `ranking` the project can give a filament slot to. A mix `reusable`
    // reports as already having a fixed slot costs nothing; any other uses up one of `free_slots`, and
    // is skipped once they run out - so the palette never offers a colour a bake could not print.
    static std::vector<PaletteEntry> pick_mixes(const std::vector<PaletteEntry> &ranking, int count, int free_slots,
                                                const std::function<bool(const PaletteEntry &)> &reusable);

    // The printable palette: the loaded filaments, entry i being filament i, followed by `mixes`.
    static std::vector<PaletteEntry> make_palette(const std::vector<ColorRGBA> &filaments,
                                                  const std::vector<PaletteEntry> &mixes);

    // Maps an image colour to the closest entry of `palette`, perceptually (CIEDE2000 over CIELAB - a
    // plain RGB distance picks visibly wrong filaments, most obviously between a saturated colour and
    // a grey of similar brightness).
    //
    // Precomputed into a lookup cube rather than matched per call: the subdivision's colour criterion
    // samples up to seven points per triangle and re-samples both children of every split, so a live
    // match would dominate the refinement. The returned closure owns the cube, so it is safe to hand
    // to a worker thread and outlives the palette it was built from.
    static ColorQuantizeFn make_palette_quantizer(const std::vector<PaletteEntry> &palette);

    // The filament (0-based) each entry of `palette` prints in, by palette index: a single filament is
    // itself, a mix is the slot `slot_for_mix` returns for it. Only the mixes `triangle_color` actually
    // uses (palette index + 1 per triangle, 0 for none) are asked for, since asking is what creates a
    // slot. A mix that gets no slot (-1) prints in its dominant component; one nothing uses maps to -1.
    //
    // This is what the bake writes into the paint: a palette index is a filament only for the single
    // filaments, while a mix's slot can sit anywhere among the project's mixed slots.
    static std::vector<int> palette_filaments(const std::vector<PaletteEntry> &palette,
                                              const std::vector<uint8_t> &triangle_color,
                                              const std::function<int(const PaletteEntry &)> &slot_for_mix);

    // Everything the jobs need to colour with, for the current volume: the palette, its single-filament
    // part, and the despeckle passes. Empty when no layer is actually colouring. Read-only: no filament
    // slot is created here, only when a bake commits (see palette_filaments()).
    TextureColorSettings color_settings_for(const ModelVolume &mv);

    // The printable palette for the current volume and project, rebuilt only when what it depends on
    // changes - see the definition for why that caching is not optional.
    const std::vector<PaletteEntry> &cached_palette();
    // The quantizers for the cached palette and for its single filaments alone (flat-colour images),
    // filled on first use. Only the subdivide preview matches colours on this thread - the jobs build
    // their own from the palette they capture - so a palette rebuild, such as every step of a count
    // drag, costs no lookup cube unless that preview asks for one.
    std::pair<ColorQuantizeFn, ColorQuantizeFn> palette_quantizers();
    std::vector<PaletteEntry> m_palette_cache;
    ColorQuantizeFn           m_palette_quantizer;
    ColorQuantizeFn           m_palette_pure_quantizer;
    // Set when a rebuild changed the palette the previews were drawn with; cleared by rebuild_preview().
    bool                      m_palette_changed = false;
    // What the cache was built from.
    std::vector<ColorRGBA>                                   m_palette_filaments;
    std::vector<std::shared_ptr<std::vector<unsigned char>>> m_palette_images; // the colouring layers' images
    std::optional<std::vector<PaletteEntry>>                 m_mix_ranking;    // rank_mixes(), computed on demand
    bool                                                     m_palette_mixing     = false;
    int                                                      m_palette_mix_count  = 0;
    int                                                      m_palette_free_slots = 0;
    std::vector<std::string>                                 m_palette_slots;  // the project's mixed slots

    // The loaded physical filaments, clamped to the states mmu_segmentation_facets can address.
    static std::vector<ColorRGBA> filament_palette();

    // The Normal preview's triangles, grouped by the palette entry they will print in. Colour is per facet
    // and the palette is small, so the mesh is uploaded once with its index buffer
    // sorted by colour and drawn as one GLModel::render(range) per group - which needs no per-vertex
    // colour attribute, and so no change to GLModel's vertex layouts.
    //
    // The *index buffer* is what gets reordered, never m_preview_its: the paint overlay and the
    // wireframe index into that by the volume's own triangle numbering (the bake is
    // topology-preserving), and permuting it would silently misplace both.
    using PreviewColorRun = TextureDisplacementPreviewColorRun;
    std::vector<PreviewColorRun> m_preview_color_runs;

    // The displaced preview of each painted model part *other* than the one owning the layer stack. That
    // part keeps m_preview_glmodel and m_preview_its, which the paint overlays, the wireframe and the UV
    // and seam editors are all keyed to; the remaining parts of a multibody object only need their
    // geometry drawn, so that is all this holds. Built by the same preview job, one entry per part.
    //
    // Held behind unique_ptr because GLModel owns GPU buffers and has no move constructor: a vector of
    // them by value would copy the handles on reallocation and free them twice.
    struct PartPreview
    {
        ObjectID                     volume_id;
        GLModel                      glmodel;
        std::vector<PreviewColorRun> color_runs;
    };
    std::vector<std::unique_ptr<PartPreview>> m_part_previews;
    // The part `preview` was built for, or nullptr if it has gone away or had its mesh replaced since -
    // in which case that part's own volume is drawn instead of a preview that no longer describes it.
    const ModelVolume *preview_part(const PartPreview &preview) const;
    // Whether the true-displacement view has anything to draw. Asking m_preview_glmodel alone would
    // hide the real volumes behind an empty preview whenever only another part is painted.
    bool has_true_preview() const { return m_preview_glmodel.is_initialized() || !m_part_previews.empty(); }
    // The preview mesh as it is uploaded: when the run reported a palette entry per triangle, the index
    // buffer is reordered so that each palette colour becomes one contiguous draw range (returned in
    // `runs`); otherwise `its` is handed back unchanged and `runs` stays empty. Only the index buffer is
    // permuted, never the vertices - see PreviewColorRun.
    static indexed_triangle_set group_preview_by_color(const indexed_triangle_set   &its,
                                                       const std::vector<uint8_t>   &triangle_color,
                                                       const std::vector<ColorRGBA> &entry_colors,
                                                       std::vector<PreviewColorRun> &runs);
    // True if any of the volume's layers would actually colour something: colour turned on, and a
    // texture that has colour to give. What decides whether a palette is captured into a job at all,
    // and so whether the colour criterion and the mmu write ever run.
    static bool any_layer_colors(const ModelVolume &mv);

    // The model's own colour paint (mmu_segmentation_facets) as the gizmo draws it over its surface: the
    // sub-triangles painted in a filament, grouped by that filament. NONE - the volume's own filament - is
    // left out, so those triangles keep the gizmo's neutral, as they do in the preview.
    struct PaintedColors
    {
        indexed_triangle_set facets; // over the paint's whole vertex array
        std::vector<int>     source; // per triangle of `facets`: the model triangle it lies in
        std::vector<int>     state;  // per triangle of `facets`: its filament state, 1-based

        // The triangles of `facets` outside the model triangles `excluded` marks, in order. A model
        // triangle past the end of `excluded` is not excluded.
        std::vector<size_t> outside(const std::vector<bool> &excluded) const;
    };
    static PaintedColors painted_colors(const TriangleMesh &mesh, const TriangleSelector::TriangleSplittingData &paint);

    // The view while the UV editor's selected islands are highlighted on the model. The highlight lies on the
    // undisplaced surface, so the Normal view's relief hides it wherever it rises: Normal gives way to Fast
    // while islands are selected and comes back once none are. A view the user clicks in the View row is
    // theirs - the pane's background buttons are not a pick, Height only meaning "the texture view".
    struct IslandViewFollow
    {
        bool shown       = false; // the highlight, as of the last step()
        bool switched    = false; // Fast was switched on for the highlight, so Normal comes back once it is gone
        bool keep_normal = false; // the user picked Normal in the View row while the highlight was shown
        // The view to apply this frame (0 Normal, 1 Fast), or -1 for none. `view` is the one on screen, numbered as
        // apply_view_mode() takes it; `debug_open` a debug stage on screen, which holds Normal itself.
        int  step(bool shown_now, int view, bool debug_open);
        // A View row button clicked, the active one included. The row is drawn after step() in the same frame,
        // so `shown` is this frame's.
        void picked(int view)
        {
            switched    = false;
            keep_normal = shown && view == 0;
        }
    };

    void render_painter_gizmo() override;

    // Busy while the image adjustment preview has a pass in flight or one still to start for the
    // latest slider values. Its displacement preview runs on the plater's job worker.
    bool is_busy() const override;

    // Imports the height map at `path` into the texture library and puts it on the active layer,
    // as the library's import tile does after its file dialog. False with `error` saying why not.
    bool import_texture(const std::string &path, std::string &error);

    // Intercepts mouse input while "Adjust Texture" mode is on (dragging the on-canvas offset/
    // rotation handles instead of painting); otherwise forwards to the normal painting handling.
    bool on_mouse(const wxMouseEvent &mouse_event) override;

    // Leaves the mouse wheel to the camera while the brush is hidden (seam marking, "Adjust Texture");
    // otherwise forwards to the normal painting handling.
    bool gizmo_event(SLAGizmoEventType action, const Vec2d &mouse_position, bool shift_down, bool alt_down, bool control_down) override;

protected:
    void        on_render_input_window(float x, float y, float bottom_limit) override;
    std::string on_get_name() const override;
    // Never in the assemble view: its toolbar does not offer this gizmo, and every preview here is drawn
    // with the main canvas's instance transform. The base alone would let the keyboard shortcut open it there.
    bool        on_is_activable() const override;

    wxString handle_snapshot_action_name(bool shift_down, Button button_down) const override;

    std::string get_gizmo_entering_text() const override { return _u8L("Entering Texture tool"); }
    std::string get_gizmo_leaving_text() const override { return _u8L("Leaving Texture tool"); }
    std::string get_action_snapshot_name() const override { return _u8L("Texture tool editing"); }

    // The panel's Paint / Erase toggle swaps what the two buttons do, so the right button always does the
    // opposite of the left. Shift still erases in both modes (GLGizmoPainterBase::gizmo_event()).
    EnforcerBlockerType get_left_button_state_type() const override { return m_erase_mode ? EnforcerBlockerType::NONE : EnforcerBlockerType::ENFORCER; }
    EnforcerBlockerType get_right_button_state_type() const override { return m_erase_mode ? EnforcerBlockerType::ENFORCER : EnforcerBlockerType::NONE; }

private:
    bool on_init() override;
    void update_model_object() override;
    void update_from_model_object(bool first_update) override;
    void on_opening() override {}
    void on_shutdown() override;
    PainterGizmoType get_painter_type() const override;

    // The model part that owns the object's texture layer stack, its options, and the unwrap the UV and
    // seam editors work on: the first model part of the current object. Those are object-wide settings
    // kept on one part rather than copied onto all of them. Returns nullptr if there is no model part.
    //
    // This is *not* the set of parts a bake acts on - see painted_parts(). Reading the layer stack and
    // baking are different questions, and answering the second one with this is what made texture
    // displacement ignore every part of a multibody object but the first.
    ModelVolume*       texture_volume();
    const ModelVolume* texture_volume() const;
    // The object and instance the tool is on, or nullptr and 0. The selection data is released when
    // the tool closes, and jobs and deferred calls land after that, so nothing here may assume it.
    ModelObject*       selected_object() const;
    int                selected_instance() const;

    // Every model part of the current object, in the object's own volume order - which is also the
    // order update_from_model_object() builds m_triangle_selectors in, so index i here is selector i.
    std::vector<ModelVolume *> texture_parts();
    // The parts a bake or a preview acts on: those of texture_parts() carrying paint in at least one
    // slot. Empty when nothing is painted anywhere on the object, which is what the Bake button and its
    // "nothing is painted" check test.
    std::vector<ModelVolume *> painted_parts();
    bool                       any_part_painted() const;

    // The object's layer stack as it applies to `part`. The stack itself lives on texture_volume(), but
    // four of each layer's fields index *that* part's mesh and the chart ids of *its* unwrap - the LSCM
    // seam edges, the island placements, their join groups and the per-vertex uv overrides. Carried onto
    // another part they would address triangles and charts that have nothing to do with it, so they are
    // dropped and that part unwraps on its own. Everything else - the image, depth, tiling, projection
    // method, blend mode, colour - applies unchanged, since every part is baked in the one texture frame
    // anchored at texture_anchor(); that is what lets one stack texture a whole multibody object.
    std::vector<TextureDisplacementLayer> layers_for_part(const ModelVolume &part) const;
    // The world point the object's texture is anchored at: texture_volume()'s origin. Every part is
    // baked and previewed in the frame anchored there (see texture_displacement_bake_frame()), so a
    // tiled pattern runs on across the parts and a view projection lands where it was aimed on each.
    Vec3d texture_anchor() const;
    // For each of `parts`, at the same index: how far the object's lowest point lies below that part's
    // own, in mm - what its bake lowers its resting plane by, so every part is clamped against the one
    // plane the object rests on. 0 for the lowest part, and so for a single-part object.
    std::vector<float> resting_drops(const std::vector<ModelVolume *> &parts);
    // Where prepare_mesh() samples `part`'s texture: the frame its bake samples in when the object has
    // several model parts, so they are all refined for one continuous texture. A single-part object
    // keeps the identity, the frame it has always been refined in.
    Transform3d prepare_texture_frame(const ModelVolume &part);

    // `chroma` picks the kind: a relief layer, a height map pushed into the surface, or a ChromaStack
    // picture, a colour picture made of filament swaps. The kind is a property of the layer and is
    // fixed when it is created - there is no panel-wide mode, so a plaque can carry a picture on its
    // face and a knurl on its rim at the same time.
    // `pick_picture` opens the picture gallery on a new ChromaStack layer; the start dialog has already
    // chosen one and passes false.
    void add_texture_layer(bool chroma = false, bool pick_picture = true);
    void remove_texture_layer(int slot);
    // Moves the layer in `slot` to position `to_index` of the slot-ordered stack (an insertion index,
    // 0..layer count), which is the order blend modes apply in. Layers keep their data; what moves is
    // the slot each one occupies, so their paint masks move with them on every model part.
    void move_texture_layer(int slot, int to_index);
    // Exchanges everything two slots hold - layer definition, paint masks, panel caches. No snapshot and
    // no selector reload; move_texture_layer() does both once around a run of these.
    void swap_layer_slots(int slot_a, int slot_b);
    void set_active_layer(int slot); // flushes the previous layer's edits, then reloads selectors
    // `own_snapshot` false when the caller has already taken an undo step that is meant to cover the
    // displacement too - see bake_standard().
    void bake(bool own_snapshot = true);

    // Standard (0) vs Pro (1), driven by the two-position slider in the panel header.
    //
    // Pro is the panel as it has always been: every geometry-preparation control is visible and the
    // user drives Remesh, Subdivide and Bake themselves, in whatever order they like. Standard hides
    // all of that, pins it to one fixed recipe, and folds it into the Bake button - paint, press Bake,
    // done - so the common case does not require knowing that a height map can only move vertices that
    // already exist. Nothing about Pro changed when Standard was added.
    int  m_panel_mode = 0;
    // The panel as the ChromaStack button opens it (open_chroma_mode()): the picture's card and nothing a
    // relief layer needs - no other layers, no Standard / Pro, no mesh preparation, and no painting on a
    // plate made for the picture, whose face is painted already.
    bool m_chroma_mode = false;
    bool pro_mode() const { return m_panel_mode != 0 && !m_chroma_mode; }
    // Pins every control Standard mode hides to its preset value. Idempotent, called each frame while
    // Standard is active so what Preview shows is always what Bake will do. Returns true if it actually
    // changed something, so the caller can invalidate the preview.
    bool apply_standard_mode_presets(ModelVolume *mv);
    // Copies the panel's own state (active layer, Standard/Pro) onto the volume, so the project file
    // can carry it. Cheap and idempotent - called wherever either of the two changes.
    void store_panel_state();
    // Standard mode's Bake: remesh to an even density, refine where the texture bends, then displace.
    // The order matters and is the whole reason this is one button - a height map can only move
    // existing vertices, so the mesh has to be prepared first, and remeshing after painting would drop
    // the paint if it were not carried across (see prepare_mesh()).
    void bake_standard();

    // Queues one prepare_mesh() run on the job worker and commits its result when it lands. Every
    // mesh-preparation button goes through here - Pro's Remesh, Pro's adaptive Subdivide and Standard's
    // Bake differ only in which stages `params` enables and in what happens afterwards:
    //  - `snapshot_name` is the single undo step the commit opens. With `then_bake` it is also the step
    //    the displacement job that follows commits into, rather than pushing its own - an undo landing
    //    between the two would leave a mesh carrying every added triangle and no relief on it, and
    //    baking again from there would prepare it a second time.
    //  - `unchanged_msg`, when not empty, is shown if the run had nothing to do. Standard's Bake passes
    //    nothing: a mesh that already meets the criteria is not an error there, it just goes straight
    //    on to the displacement.
    //  - `scope` is which of the object's model parts to prepare. Anything feeding a displacement
    //    prepares exactly the parts that displacement will move; a plain Remesh is a mesh operation on
    //    the object and takes all of them, so painting the rest of a multibody object afterwards has a
    //    dense enough mesh to show relief on.
    enum class PrepareScope { PaintedParts, AllParts };
    void queue_prepare(const TextureDisplacementPrepareParams &params, const std::string &snapshot_name,
                       bool then_bake, const std::string &unchanged_msg,
                       PrepareScope scope = PrepareScope::PaintedParts);
    // Set from queue_prepare() until its job's result has been committed. Distinct from
    // m_bake_in_progress because Standard's Bake sets both in turn, and because every button that would
    // read or replace the mesh has to stay disabled for the whole of it.
    bool m_prepare_in_progress = false;

    // How one layer's paint sits on the pre-subdivision mesh, precise enough to carry across the
    // refinement without rounding each source triangle to wholly painted or not.
    //
    // Rounding is what made the outline of a painted region come out ragged: a source triangle near a
    // smooth brush boundary is wholly painted essentially at random, so "painted iff the source was
    // full" turns a clean curve into a noisy fringe of isolated painted and unpainted triangles - and
    // once the border band refines the mesh there, that fringe is reproduced faithfully instead of
    // being blurred away by coarse geometry.
    struct LayerPaintMap
    {
        std::vector<uint8_t>              full;       // per source triangle: covered edge to edge
        std::vector<int>                  part_start; // CSR offsets into `part`, size (source tris + 1)
        std::vector<std::array<Vec3f, 3>> part;       // painted pieces of partly covered source triangles
        bool empty() const { return full.empty(); }
    };
    // Rebuilds every layer's mask on a subdivided mesh from `source` (new triangle -> the input triangle
    // it descends from) and the pre-subdivision coverage in `paint`.
    static TextureDisplacementFacetsData masks_after_subdivision(
        const TriangleMesh &new_mesh, const std::vector<int> &source,
        const std::array<LayerPaintMap, TEXTURE_DISPLACEMENT_MAX_LAYERS> &paint);
    // False means the remesh failed or changed nothing (CGAL signals failure by handing the input back),
    // and `out` must not be used. `target_edge_mm` is a request rather than a promise: it is clamped
    // against the part's surface area first, because CGAL's cost grows with the square of 1/target.
    static bool plan_remesh(const indexed_triangle_set &src, float target_edge_mm, float sharp_angle_deg,
                            indexed_triangle_set &out);

    // Marks every facet of every model-part volume as painted for the currently active layer -
    // "whole model" as an alternative to brushing/clicking every triangle by hand.
    void select_whole_model();

    // The mesh raycasters are built one per model-part volume, in that order; this is the texture
    // volume's slot among them, or -1 if it has none (no selection, or the lists disagree).
    int texture_volume_raycaster_index() const;

    // Paints exactly the facets currently visible from the camera onto the active layer, on every model
    // part, replacing whatever that layer had painted on each. "Visible" is two tests: the facet faces
    // the camera, and its centroid is not hidden behind other geometry of any part (a real raycast, so
    // a concave part's far inner wall is correctly excluded). When `uv_clip` is given (the projection
    // frame's matrix), facets whose centroid falls outside the frame's uv unit square are skipped first
    // - which both clips the selection to the frame and spares the raycast for everything outside it.
    // Costs one ray query per surviving facet and part, so it is a one-shot action, never a per-frame
    // one. Returns the number of facets selected.
    int select_visible_faces(const std::array<float, 12> *uv_clip = nullptr);

    // When set, "Capture current view" also re-selects the visible faces, so the viewpoint the
    // projector was captured from and the area it projects onto stay the same. Independent of the
    // projection frame below: this takes every visible facet, the frame clips to its rectangle.
    // Off by default, because turning it on replaces whatever the layer had painted.
    bool m_project_only_visible = false;

    // The projection-frame overlay for a ViewProjected layer: a semi-transparent window dragged over
    // the 3D view whose border becomes the projection's edge. Created lazily and owned here; hidden
    // rather than destroyed when closed, so reopening keeps it where the user left it.
    TextureProjectorFrame *m_projector_frame   = nullptr;
    int                    m_projector_opacity = 140;
    // What the overlay's texture was last built from, so repeated updates don't rebuild the bitmap
    // from unchanged pixels. Same shape as the m_thumbnail_source/m_thumbnail_smoothing pair above.
    const void *m_projector_tex_source    = nullptr;
    float       m_projector_tex_smoothing = -1.f;
    void show_projector(bool show);
    // Pushes the active layer's texture into the overlay. Cheap, and a no-op while it is hidden.
    void update_projector();
    // Reads the overlay's rectangle and commits it as the layer's projection: builds the exact
    // projective local->uv matrix from the camera and that rectangle, turns tiling off so the border
    // is a hard edge, and repaints the layer with the visible facets inside the frame. Returns the
    // number of facets selected, or -1 if the frame could not be used at all.
    int apply_projection_frame();

    // Uniformly subdivides the volume's mesh (see libslic3r::subdivide_mesh_uniform()) so a
    // low-poly input model has enough vertices to actually show texture-displacement detail.
    // A real, committed geometry change (like Bake), so it needs its own snapshot; unlike Bake it
    // has no target region, so any not-yet-baked paint on the volume is dropped rather than
    // remapped (texture-displacement paint has no remap-across-topology-change support yet).
    void subdivide_model();

    // The layer height map's width / height, for apply_uv_transform()'s non-square handling. 1 when
    // there is no usable texture.
    static float layer_texture_aspect(const TextureDisplacementLayer &layer);

    // Returns a cached GPU thumbnail of layer's texture (decoding + uploading it the first time it
    // is requested, or whenever its image_data changes), or nullptr if it has no usable texture.
    // Panel-sized: box-filtered down to THUMBNAIL_MAX_PX, which is right for a list row and wrong for
    // anything the shader samples - see get_layer_height_texture().
    GLTexture *get_layer_thumbnail(const TextureDisplacementLayer &layer);

    // The same texture at full resolution, for the fast-preview shader. One slot, shared by whichever
    // layer is active, because that is the only one the preview shader ever shades.
    GLTexture *get_layer_height_texture(const TextureDisplacementLayer &layer);
    // The layer's colour texture for the fast preview's per-fragment quantization. Null when the
    // layer is not colouring or its texture is grayscale.
    GLTexture *get_layer_color_texture(const TextureDisplacementLayer &layer);

    // A texture from the picker's library (see slic3r/GUI/TextureLibrary.hpp), read and uploaded
    // once and then kept for the gizmo's lifetime. The decoded bytes are held alongside the GPU
    // thumbnail so that picking the texture can hand the layer this very same image_data buffer -
    // which both avoids re-reading the file and lets decode_height_texture()'s own cache (keyed by
    // exactly this pointer) hit immediately on the first bake/preview.
    struct LibraryTexture
    {
        std::shared_ptr<std::vector<unsigned char>> image_data;
        std::unique_ptr<GLTexture>                  thumbnail;
    };
    const LibraryTexture *get_library_texture(const std::string &path);

    // The texture library: a popup grid of thumbnails beside the panel, shipped textures and the user's
    // own under separate headings, with a tile that imports an image from disk. Opened for
    // m_picker_slot by a click on a layer's thumbnail or name. `panel_min`/`panel_max` are the panel
    // window's screen rectangle, which the popup is placed against.
    void render_texture_library_popup(const ImVec2 &panel_min, const ImVec2 &panel_max);
    int  m_picker_slot         = -1;
    bool m_picker_open_request = false;
    // Set when the popup opens, so the next layout scrolls the layer's current texture into view.
    bool  m_picker_reveal_selected = false;
    float m_picker_scroll_target   = 0.f;  // see ease_wheel_scroll()
    float m_picker_scroll_applied  = -1.f;
    void set_layer_texture(TextureDisplacementLayer &layer, const TextureLibraryEntry &entry);
    void import_custom_texture(TextureDisplacementLayer &layer);
    // What import_custom_texture() does with the file its dialog picked.
    bool import_texture(TextureDisplacementLayer &layer, const std::string &path, std::string &error);

    // ---- ChromaStack (see libslic3r/ChromaStack.hpp) ----
    //
    // A ChromaStack layer is an ordinary texture displacement layer whose height map is computed rather
    // than imported: the picture the user picked is kept in `chroma_source`, the stack in
    // `chroma`, and `image_data` holds whatever the last solve produced. Everything downstream -
    // projection, preview, bake - therefore needs no changes at all, and this is the whole of the
    // feature's GUI side: pick a picture, edit the stack, solve, hand the filament swaps to the
    // object's height ranges.

    // The project's loaded filaments as the colour model sees them: colour from the project, TD from
    // each filament's preset. Index is the filament index the swaps are written from.
    static std::vector<ChromaFilament> chroma_filaments();
    // The layer height the print profile is set to, mm; 0 when there is no print preset. The solve is
    // only valid for the layer height it was run at, so the panel compares it against the stack's.
    static float print_layer_height();

    // Where the active layer's painted patch sits, in the object's own printed coordinates - which is
    // what the stack has to be lined up with, because a filament swap happens at a print Z and the
    // relief grows upward from this patch.
    struct ChromaPatch
    {
        bool  valid     = false;
        float top_mm    = 0.f; // the patch's surface above the bottom of the object
        float spread_mm = 0.f; // how far from flat the patch is in Z; 0 is a horizontal face
        // How far from level the patch tilts, in degrees from the print axis. `tilt_deg` is the
        // steepest tenth of it by area rather than its steepest triangle, so one stray facet on a
        // rounded edge does not speak for the whole patch; `tilt_mean_deg` is what it mostly is.
        float tilt_deg      = 0.f;
        float tilt_mean_deg = 0.f;
        // The patch's extent in the plane the texture is projected from, in the bake frame - i.e. the
        // (x, y) the Z-facing plane of the tri-planar projection samples by. This is what the picture
        // has to be placed against: tiling_scale and offset are in that space, not in the patch's.
        Vec2f planar_min = Vec2f::Zero();
        Vec2f planar_max = Vec2f::Zero();
    };
    ChromaPatch chroma_patch(const TextureDisplacementLayer &layer) const;
    // The painted surface on the picture's own grid: cos(tilt) per texel, for chroma_tilt_relief().
    // Empty when nothing is painted or the picture does not land on the patch at all.
    ChromaSurface chroma_surface(const TextureDisplacementLayer &layer, int width, int height) const;
    // The painted face's height in layers, which is what the stack's base has to be: -1 when nothing
    // is painted yet or there is no layer height to divide by.
    int         chroma_measured_base(const TextureDisplacementLayer &layer) const;
    // Extracting the painted patch is far too expensive to repeat once a frame, which is how often the
    // panel wants the number. The paint's own timestamp and the transform the patch was measured in are
    // between them everything the answer depends on.
    mutable std::array<ChromaPatch, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_patch_cache{};
    // Set when a generated plate's own dimensions change, so the mesh is rebuilt once the controls
    // settle rather than once per keystroke - a rebuild triangulates the whole face again.
    std::array<bool, TEXTURE_DISPLACEMENT_MAX_LAYERS>                  m_chroma_plate_dirty{};
    mutable std::array<uint64_t, TEXTURE_DISPLACEMENT_MAX_LAYERS>      m_chroma_patch_stamp{};
    mutable std::array<Transform3d, TEXTURE_DISPLACEMENT_MAX_LAYERS>   m_chroma_patch_trafo{};
    // The patch is measured in two frames at once - the instance's, for the print height, and the
    // bake's, for the placement - so both are part of what the cached answer depends on.
    mutable std::array<Transform3d, TEXTURE_DISPLACEMENT_MAX_LAYERS>   m_chroma_patch_bake{};

    // Makes a plate for a picture that has no model of its own: builds a slab proportioned by the
    // chosen picture, with the chosen frame around it, puts it on the build plate, paints the
    // picture's face and opens this gizmo on it with the stack already solved.
    void create_picture_plate(const ChromaStartChoices &choices);

public:
    // A plate made for the picture in `choices`, with the tool open on it in its ChromaStack mode. See
    // start_chroma_stack() in ChromaStackStart.hpp, which the toolbar's ChromaStack button calls.
    void start_chroma_stack(const ChromaStartChoices &choices);
    // Opens the tool on the selected object in its ChromaStack mode: only the picture's card, under its
    // own name, the way the Texture tool's button opens the tool for relief. The mode lasts until the
    // tool closes.
    void open_chroma_mode();

private:
    // Marks the first `count` triangles of the volume's mesh as painted for `slot`, which is the
    // picture's own face - chroma_plate_mesh() puts it first for exactly this.
    static void chroma_paint_face(ModelVolume &mv, int slot, size_t count);

    // Picks a colour picture for the layer, turns ChromaStack on, and seeds a stack from the loaded
    // filaments and the patch if the layer has none yet. Solves straight away, so the relief appears
    // without a second click.
    // Opens the picture gallery for this layer. The gallery is a modal window, so the open is deferred
    // out of the ImGui pass and chroma_set_picture() is what runs on the other side of it, finding the
    // layer again by slot.
    void chroma_pick_picture(TextureDisplacementLayer &layer);
    void chroma_set_picture(int slot, const std::string &path);
    // The same two-step for the frame gallery: a frame is chosen by looking at frames, and what the
    // plate stores is which one plus the cross-section resolved from it for this frame's size.
    void chroma_set_frame(int slot, const ChromaFramePick &pick);
    // Re-resolves that cross-section after the frame's width or rise changes. Does nothing for a plate
    // with no gallery frame, or one whose frame file has gone missing.
    void chroma_refresh_frame(TextureDisplacementLayer &layer);
    // Lays one copy of the picture over the painted patch, which is what a picture wants and a tiling
    // texture does not.
    void chroma_fit_picture(TextureDisplacementLayer &layer);
    // Switches a layer between the two kinds, from the chip in its header. Keeps everything: a
    // picture's stack survives a trip through being a relief layer, and a relief layer's texture
    // becomes the picture it is solved from.
    void chroma_convert_layer(TextureDisplacementLayer &layer, bool to_chroma);
    // Queues a solve on the UI worker and returns at once; the height map is replaced in the
    // completion handler. `silent` for the automatic path, which must not put a dialog in front of
    // someone who was only dragging a number. Returns false only when there is nothing to solve -
    // whether the solve itself succeeds is not known yet.
    //
    // Nothing is cleared on the way in: the card keeps showing the last prediction and the model keeps
    // its last relief until a better one arrives, which is the whole point of doing this off-thread.
    bool chroma_solve_layer(TextureDisplacementLayer &layer, bool silent = false);
    // The same solve, run to completion on this thread at the picture's full resolution. The live path
    // works at CHROMA_SOLVE_PREVIEW_PX so the panel keeps up; a bake has to have the real thing, and is
    // long enough already that one more pass does not register. Returns false if nothing was solved.
    // `solve_out`, when given, comes back carrying the solve's own layer counts on the solve's own
    // grid - everything chroma_split_bands() needs and nothing the layer keeps anywhere else.
    bool chroma_solve_layer_blocking(TextureDisplacementLayer &layer, ChromaSolve *solve_out = nullptr);
    // The plate turned into the parts a flat tile is printed from: one per filament, plus the one that
    // fills what the picture leaves empty. Takes the slot rather than the layer because it replaces
    // the volume the layer lives on; see the implementation for what a flat tile is and why it is a
    // different object from the plate.
    void chroma_make_flat_tile(int slot);
    // What Bake turns a ChromaStack plate into: ChromaFlatMode's own order for the three flat tiles -
    // 0 ClearInFront, 1 BackingBehind, 2 FlatStack - and 3 for the terraced plate, which is not a flat
    // tile at all and is what this gizmo has always baked. An int rather than the enum so the panel's
    // header does not have to know about the splitter's.
    int m_chroma_flat_mode = 3;
    // Fills in everything a solve needs from the live Model, so the job itself touches none of it.
    // False when the layer, the volume or the selection cannot supply it.
    bool chroma_solve_input(const TextureDisplacementLayer &layer, ChromaSolveInput &out, int max_solve_px) const;
    // Takes a finished solve's result into the layer and the panel. Looks the layer up by slot rather
    // than holding a reference: a result can land after the layer was removed or the gizmo reopened.
    void chroma_apply_solve(int slot, ChromaSolveResult &&result);

    // What a solve's answer actually depends on: the stack, the picture, and how the patch is tilted.
    // Plate size, backing thickness and frame shape are *not* in it, and that is not an oversight -
    // chroma_palette() makes every base layer the bottom band's own colour, so the solver's choice set
    // is invariant to base_layers, and a generated plate's picture face is flat, so there is no tilt
    // correction to redo either. Re-fitting the placement and rewriting the swap heights is the whole
    // of what those controls need, and skipping the solve is what makes dragging the Size field
    // bearable.
    uint64_t chroma_solve_key(const TextureDisplacementLayer &layer) const;
    std::array<uint64_t, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_solve_key{};
    // Raised on every queue, so a job that has been superseded mid-run aborts instead of finishing a
    // result nobody will use. Shared with the worker, as the preview's counter is.
    std::shared_ptr<std::atomic<uint64_t>> m_chroma_generation = std::make_shared<std::atomic<uint64_t>>(0);
    std::array<bool, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_solve_running{};
    std::array<bool, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_solve_pending{};
    // Set while the live path has written a reduced-resolution height map, so a bake knows to solve
    // the picture properly first. Cleared by a full-resolution solve.
    std::array<bool, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_solve_coarse{};
    // Whether the swaps should be written once the solve lands, which is what the synchronous path
    // did on its way out.
    std::array<bool, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_apply_after_solve{};

    // The chroma layer occupying `slot`, or nullptr. For completion handlers, which must not hold a
    // layer reference across a job.
    TextureDisplacementLayer *chroma_layer_in_slot(int slot);

    // Queues the plate's triangulation on the worker and swaps the mesh in when it lands. The old
    // plate stays on screen meanwhile. Returns false when there is no generated plate to rebuild.
    bool chroma_queue_plate(TextureDisplacementLayer &layer);
    void chroma_apply_plate(int slot, ChromaPlateResult &&result);
    std::array<bool, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_plate_running{};
    // Its own counter rather than the solve's: a solve queued while a plate is being triangulated
    // would otherwise read as "this plate is superseded" and the job would come back empty, leaving
    // the plate stale with nothing left to ask for it again.
    std::shared_ptr<std::atomic<uint64_t>> m_chroma_plate_generation = std::make_shared<std::atomic<uint64_t>>(0);
    // Writes the stack's filament swaps onto the object as height ranges. `silent` for the automatic
    // path: it writes only when the ranges are the ones this stack wrote, or there are none, and
    // otherwise leaves them alone rather than asking.
    void chroma_apply_swaps(TextureDisplacementLayer &layer, bool silent = false);
    // The stack's swaps as the object's height ranges already express them.
    bool chroma_swaps_applied(const TextureDisplacementLayer &layer) const;
    // Whether writing the swaps would take over ranges this stack did not write - which is the one
    // case the automatic path refuses, and the only reason the card ever mentions swaps at all.
    bool chroma_swaps_blocked(const TextureDisplacementLayer &layer) const;

    // Keeps the layer in step with itself: the solve and the swaps are not things to remember to press.
    // Called every frame; does the work once the stack has been still for a moment, since a solve on
    // every keystroke of a layer count would be a stutter and a reslice each time.
    void chroma_settle(TextureDisplacementLayer &layer);
    // Keeps an automatic base at the height of the painted face, for a picture painted onto a model.
    // Called every frame, before chroma_settle(), so painting on any step moves the swaps with the face.
    void chroma_follow_face(TextureDisplacementLayer &layer);
    // Puts a filament loaded into the project after the stack was made into the stack, as a band on
    // top, and re-solves. Called every frame beside chroma_follow_face(); see ChromaStack::filaments_seen.
    void chroma_follow_filaments(TextureDisplacementLayer &layer);
    // Marks the stack as changed. The debounce starts from the last change, so a drag settles once.
    void chroma_touch(int slot);
    std::array<int64_t, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_settle_at{}; // ms, 0 = nothing pending

    // Chooses `count` of the loaded filaments for the layer's picture, and their order, then solves.
    void chroma_pick_colors(TextureDisplacementLayer &layer, int count);
    // How many colours to spend, per slot. Both the picker and the suggestion take it.
    std::array<int, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_pick_count{};

    // Works out the colours this picture would most like to be printed in, owned or not, and shows
    // them. The stack can only be built from filaments that exist; this is the answer to the question
    // that asks instead which ones ought to.
    void chroma_suggest(TextureDisplacementLayer &layer, int count);
    // Builds the stack from the last suggestion, taking the filament of the user's nearest each
    // suggested colour. A list of colours to buy is only half an answer, and this is the other half:
    // the printable version of the same stack, in the same order, with the same layer counts.
    void chroma_apply_suggestions(TextureDisplacementLayer &layer);

    // ---- Retouch: painting a correction onto the picture ----
    //
    // The solve is one global decision made per pixel, and there is always somewhere it decides wrong:
    // a face that goes a band too dark, a sky that bands, a logo whose red lands on the orange below
    // it. Everything else the card offers changes the whole picture to fix one part of it. This is the
    // part that does not: a stroke over the print says "this area goes one band up", or "this area is
    // that filament", and the solve honours it where it was painted and nowhere else.
    //
    // Painted in 3D on the model rather than on a flat copy of the picture, because that is where the
    // user can see what is wrong - the error overlay is drawn there too, and the two are meant to be
    // used together. The stroke is projected into the picture's own grid through the same mapping the
    // bake samples it with, so a mask painted once holds for the coarse preview solve and the full
    // resolution one alike.
    bool on_mouse_chroma_retouch(const wxMouseEvent &mouse_event);
    // Stamps the brush into m_chroma_mask at a point on the mesh, in the volume's own coordinates.
    // False when that point lies outside the picture.
    bool chroma_stamp_at(const Vec3f &hit, const TextureDisplacementLayer &layer);
    // Turns the painted mask into an edit on the layer's stack and asks for a re-solve. A stroke that
    // covered nothing is dropped rather than stored as an edit that does nothing.
    void chroma_commit_stroke(TextureDisplacementLayer &layer);
    // The grid a retouch mask is painted on for this layer: the picture's own, capped as the live solve
    // is. Zeroes when there is no picture to measure.
    void chroma_mask_grid(const TextureDisplacementLayer &layer, int &width, int &height) const;

    bool  m_chroma_retouch_mode      = false; // the brush is active, so the mouse paints corrections
    // 0: move by layers. 1: pin to the top of a band. 2: mark the area as what the picture is about,
    // which is not an edit at all - it writes the stack's importance region instead, and what it
    // changes is which colours the filament search and the suggestions serve. This is our answer to
    // HueForge's seven luminance modes: instead of offering seven ways to map a picture, let the user
    // say which part of it matters and keep one mapping.
    int   m_chroma_retouch_kind      = 0;
    float m_chroma_importance_weight = 4.f;   // how much more that area counts than its area says
    int   m_chroma_retouch_delta     = -1;    // kind 0: how many layers, signed
    int   m_chroma_retouch_band      = 0;     // kind 1: which band, -1 meaning the bare base
    float m_chroma_retouch_radius_mm = 3.f;   // the brush, in millimetres on the print
    bool  m_chroma_retouch_painting  = false; // a stroke is in progress
    // The stroke being painted: one byte per texel of the grid below, non-zero inside. Held until the
    // button is released, then encoded into an edit - so an edit is a stroke, which is what makes one
    // of them undoable and removable as a unit.
    std::vector<uint8_t> m_chroma_mask;
    int                  m_chroma_mask_w = 0;
    int                  m_chroma_mask_h = 0;

    // The brush's own cursor: a ring lying on the surface under the pointer. The painter base class
    // draws one for its own brush, but this mode consumes the mouse before the base sees it, so it
    // draws its own - and without it a stroke is invisible until it is released and solved, which is
    // no way to aim at the one roof in a picture that is printing the wrong colour.
    void    render_chroma_brush();
    GLModel m_chroma_brush_glmodel;
    Vec3f   m_chroma_brush_point  = Vec3f::Zero();  // volume-local, where the ray last hit
    Vec3f   m_chroma_brush_normal = Vec3f::UnitZ(); // the surface there, for the ring to lie in
    bool    m_chroma_brush_valid  = false;

    // The transmission distance wedge, reached from the band whose filament it would measure: which
    // filament to print the base in, how many steps, and the step read back off the finished print.
    // Panel state rather than per layer - one of these is open at a time, and none of it outlives it.
    int m_chroma_wedge_substrate = -1;
    int m_chroma_wedge_steps     = 16;
    // The layer height the wedge is printed at, which its steps are counted in, and the first layer's
    // own, which only thickens the base. Set from the stack and the print profile when the window opens.
    float m_chroma_wedge_layer_mm = 0.08f;
    float m_chroma_wedge_first_mm = 0.2f;
    // Layers per pair on the filament combinations test print (chroma_combo_chart_mesh()).
    int m_chroma_combo_steps     = 8;
    // The band the Test prints list measures the transmission distance of.
    int m_chroma_test_band       = 0;
    int m_chroma_wedge_step      = 0;
    std::array<std::vector<ChromaSuggestion>, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_suggestion;

    // Which band has its second form open, per layer, or -1. One at a time: the five controls it holds
    // are a filament's own settings, and two rows open at once is a list that no longer reads as a
    // stack.
    std::array<int, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_band_open{};
    // The boundary being dragged on the Colors step's ramp: the band below it, or -1.
    int m_chroma_ramp_drag = -1;
    // The card's four steps, in the order of the work: the filaments it is printed in, the picture,
    // the plate and its light, and checking the result. One of them is on the card at a time. The
    // filaments come first because they are what is loaded in the printer, the one thing the user does
    // not decide here, and every later step is judged against what they can reach.
    enum ChromaStep
    {
        ChromaStepColors = 0,
        ChromaStepPicture,
        ChromaStepPlate,
        ChromaStepCheck,
        ChromaStepCount
    };
    // Which step each layer's card is on. Panel state rather than the layer's: which step somebody is
    // on is a fact about this sitting at the screen, not about the print, and a project file is the
    // wrong place to keep it.
    std::array<int, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_step{};
    // The blank plate the Image tool made with nothing selected (create_picture_plate() with no picture).
    // Closing the tool before a picture is chosen for it removes it again: it was only somewhere to start.
    ObjectID m_blank_plate_id;
    // The object the per-slot ChromaStack state below was built for. The state is indexed by slot, and
    // a slot is a layer's name within one volume, so another object's slot 0 must not inherit it: its
    // prediction, its suggestions, an armed eyedropper or an open analysis window.
    ObjectID m_chroma_state_owner;
    // Per slot: the card has already asked for its first solve on this object, so a solve that cannot
    // succeed is asked for once rather than on every settle.
    std::array<bool, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_auto_solved{};
    void     chroma_reset_object_state();
public:
    NotificationObstacle notification_obstacle() const override;
private:
    // One undo step per edit of the stack, taken with the stack as it was before the edit: the card's
    // controls change the stack directly, so without this the first Ctrl+Z after an edit went past it
    // to whatever came before - for a new plate, its creation.
    void chroma_snapshot_if_edited(TextureDisplacementLayer &layer, const ChromaStack &before);
    bool m_chroma_edit_snapshotted = false;
    // A baked plate has no paint left to bake from. Bake on one rebuilds the plate (which paints it
    // again) and bakes when that has landed; this is the request, consumed by the card's frame.
    bool chroma_try_rebake();
    bool chroma_can_rebake(const TextureDisplacementLayer *layer) const;
    bool m_chroma_rebake_pending = false;
    // The Suggest colors window, open per picture, and whether it has just been opened (it takes focus).
    std::array<bool, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_suggest_open{};
    bool m_chroma_suggest_appearing = false;
    // The Measure window, open for one band of one picture (slot and band index, -1 when closed), and
    // whether it has just been opened.
    int  m_chroma_measure_slot      = -1;
    int  m_chroma_measure_band      = -1;
    bool m_chroma_measure_appearing = false;
    // The window both of them are drawn in, beside the panel; see the definition.
    bool chroma_side_window_begin(const char *id, const std::string &title, bool &open, bool &appearing);
    void chroma_side_window_end();
    // Which parts of the Image tool's card are folded away: where the picture goes, the before and after,
    // and the steps. For the session, and the same for every picture.
    enum ChromaFold { ChromaFoldPlace = 0, ChromaFoldPicture, ChromaFoldSteps, ChromaFoldCount };
    std::array<bool, ChromaFoldCount> m_chroma_fold{};
    // A section's header row, the whole width: an arrow and the name, and a click folds or unfolds it.
    // Returns whether the section is open.
    bool chroma_fold_header(int fold, const std::string &label, float card_pad);
    // Where the divider between the picture and its print sits, as a fraction of the image's width.
    std::array<float, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_split{};
    // The picture and its print in a window of their own (see ChromaCompareFrame), which can be resized
    // and moved to another screen. Created on first use and hidden rather than destroyed when closed,
    // so it reopens where it was left; destroyed with the gizmo.
    ChromaCompareFrame *m_chroma_compare_frame = nullptr;
    // Whether the press on the card's comparison began on its open-in-a-window button, which then
    // opens the window on release instead of moving the divider.
    bool                m_chroma_compare_icon_press = false;
    // The layer it shows, and what it was last given, so a new solve or picture is pushed once.
    int                 m_chroma_compare_slot     = -1;
    const void         *m_chroma_compare_src_key  = nullptr;
    TextureAdjustments  m_chroma_compare_adjust;
    const void         *m_chroma_compare_out_key  = nullptr;
    // The picture at the solve's own resolution, the same as the print beside it, keyed by the image.
    DecodedHeightTexture m_chroma_compare_base;
    const void          *m_chroma_compare_base_key = nullptr;
    // The last solve's predicted print and error image as pixels, for that window: the card keeps only
    // their GL textures, which a window outside the canvas cannot draw.
    std::array<DecodedHeightTexture, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_preview_pixels;
    std::array<DecodedHeightTexture, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_error_pixels;
    // The whole of a ChromaStack card: the picture and what it is predicted to print, whether it is
    // ready, the row of steps, and the step that is open. The blocks below are its steps rather than
    // separate cards, and are called only from here.
    void render_chroma_card(TextureDisplacementLayer &layer, float card_pad, float content_w);
    // Moves a card to another step, putting down whatever the step being left was holding: the brush
    // belongs to Check and the placement handle to Plate.
    void chroma_set_step(TextureDisplacementLayer &layer, int step);
    void chroma_begin_measure(const TextureDisplacementLayer &layer, int band, const std::vector<ChromaFilament> &loaded);
    // A generated plate's dimensions changed: its frame is resolved again, the plate rebuilt and the
    // stack solved, on the next settle.
    void chroma_plate_changed(TextureDisplacementLayer &layer);
    // The plate's own dimensions: every row here is a measurement of the thing that comes off the bed,
    // which is why the base and which way up it prints are among them.
    // The preview cut off at a layer of the stack, on the Plate step.
    void render_chroma_layer_slider(TextureDisplacementLayer &layer, float card_pad);
    // The picture's size, and its turn on a model, above the card's steps.
    void render_chroma_placement(TextureDisplacementLayer &layer, float card_pad);
    void render_chroma_frame_picker(TextureDisplacementLayer &layer, float card_pad);
    void render_chroma_plate(TextureDisplacementLayer &layer, float card_pad, bool has_ramp);
    // Where the light is and how the rounding error is spread. Both are chosen once for a picture and
    // neither is touched on a normal pass.
    void render_chroma_light(TextureDisplacementLayer &layer, float card_pad);
    // The switches for what is drawn over the model: the printed colours, the printed layers, the error,
    // the slicer's view and the glow. Not on the card at present (see its definition). Nothing in it
    // reaches the project.
    void render_chroma_views(TextureDisplacementLayer &layer);
    // The picture's filters, each one a thumbnail of this picture under it, in a row that scrolls, and
    // the sliders behind them. A change opens the adjustment on this picture without its window, and
    // the solve follows it live; Keep writes it to the gallery and Undo drops it. Lives with the adjust
    // window, whose session it drives.
    void render_chroma_filters(TextureDisplacementLayer &layer, float width);
    // A layer's picture at thumbnail size, decoded and shrunk once per picture: the source thumbnail and
    // the filter thumbnails are both made from it, so dragging a slider re-filters 128 px, not the photo.
    const DecodedHeightTexture &chroma_thumb_base(const TextureDisplacementLayer &layer);
    std::array<DecodedHeightTexture, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_thumb_base;
    std::array<const void *, TEXTURE_DISPLACEMENT_MAX_LAYERS>         m_chroma_thumb_base_key{};
    // Per layer, the filter thumbnails and the picture they were made from.
    std::array<std::vector<std::unique_ptr<GLTexture>>, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_filter_thumbs;
    std::array<const void *, TEXTURE_DISPLACEMENT_MAX_LAYERS>                          m_chroma_filter_key{};

    // ---- Colour remaps (TextureAdjustments::remaps) on the Picture step ----
    //
    // The rows that list them, and the ways to add one: from the picture with the eyedropper, or from
    // its main colours. A remap is part of the adjustment being tried, like the sliders, so Keep writes
    // it into a new picture and Undo drops it.
    void render_chroma_remaps(TextureDisplacementLayer &layer, float width);
    // Called by the before-and-after comparison once its images are drawn: lights up the area the
    // hovered remap row (or the colour under the eyedropper) reaches, and with the eyedropper armed
    // takes the click as the colour to remap.
    void chroma_remap_compare_overlay(TextureDisplacementLayer &layer, ImDrawList *dl, const ImVec2 &p0,
                                      const ImVec2 &p1, bool hot);
    // Whether the eyedropper is armed on this layer, in which case a press on the comparison picks a
    // colour rather than moving its divider.
    bool chroma_remap_picking(const TextureDisplacementLayer &layer) const;
    // The picture as the remaps see it: the thumbnail under the adjustment being tried, without its
    // remaps and its colour reduction. What the eyedropper samples and the highlight is computed on.
    const DecodedHeightTexture &chroma_remap_base(const TextureDisplacementLayer &layer);
    // The colour of the stack's reach nearest to `c`, or `c` when there is no solve to ask.
    std::array<uint8_t, 3> chroma_nearest_printable(const TextureDisplacementLayer &layer, const std::array<uint8_t, 3> &c) const;
    // Sets the adjustment being tried on this picture, opening the session on it first if needed.
    void chroma_set_adjust(TextureDisplacementLayer &layer, const TextureAdjustments &adj);

    int                        m_chroma_remap_pick_slot = -1; // the slot the eyedropper is armed on
    // The remap row the pointer was over in the last frame, and its slot: the comparison is drawn above
    // the rows, so it reads the hover a frame late.
    int                        m_chroma_remap_hover      = -1;
    int                        m_chroma_remap_hover_slot = -1;
    int                        m_chroma_remap_hover_frame = 0; // when the rows last said so
    DecodedHeightTexture       m_chroma_remap_base;
    const void                *m_chroma_remap_base_key = nullptr;
    TextureAdjustments         m_chroma_remap_base_adjust;
    // The highlight drawn over the comparison, and the remap it shows.
    std::unique_ptr<GLTexture> m_chroma_remap_mask;
    TextureColorRemap          m_chroma_remap_mask_for;
    bool                       m_chroma_remap_mask_dirty = true; // the base changed under it
    // The adjustment a picture is being solved and shown with: the adjust session's, while that is
    // open on this layer, and none otherwise.
    TextureAdjustments chroma_live_adjust(const TextureDisplacementLayer &layer) const;
    // Opens the picture and its print in their own window, for a judgement the card's thumbnail is too
    // small to carry. Run from the event loop, not from inside the ImGui pass that asked for it.
    void open_chroma_compare(int slot);
    // Once a frame: hands that window the current picture and print when either changed.
    void sync_chroma_compare();
    // The chart of a solve's colours against the stack's reach, into any rectangle: the Check step's
    // small copy and the window it opens both draw it. `scale` sizes the dots and the line.
    void draw_chroma_diag_plot(ImDrawList *dl, const ChromaDiagnostics &diag, const ImVec2 &origin, float w, float h,
                               float scale);
    // The same two sets on the classic gamut diagram: the CIE xy horseshoe, dimmed, with two regions on
    // it, what the filaments can print and what the picture needs, and the picture's part out of reach
    // in red. The regions are diag.gamut, drawn as one texture.
    void draw_chroma_gamut_xy(ImDrawList *dl, const ChromaDiagnostics &diag, const ImVec2 &origin, float w, float h);
    // The diagram's texture and the gamut map it was built from (ChromaGamutMap::serial).
    std::unique_ptr<GLTexture> m_chroma_gamut_tex;
    uint64_t                   m_chroma_gamut_serial = 0;
    // The part of the xy plane the texture covers: x0, y0, x1, y1.
    std::array<float, 4>       m_chroma_gamut_view{};
    // The picture's `rows` largest colors out of reach, each beside the color it prints as and its share.
    void render_chroma_missed_colors(const ChromaDiagnostics &diag, float width, float max_h);
    // The two regions' names and the share of the picture out of reach, at the cursor, `width` wide.
    void draw_chroma_gamut_legend(const ChromaDiagnostics &diag, float width);
    // The hue-against-lightness chart and the ranked findings, over the 3D view. A modal for the same
    // reason the zoom is one: the panel is 420 px wide and a scatter of a picture's colours is not a
    // thing that fits in a column.
    void render_chroma_diagnostics();

    // What the card says about itself in one sentence, and the colour to say it in: no picture yet, no
    // filaments yet, still working it out, the first thing that is wrong, or that it is ready.
    //
    // One function because Bake's reason for being disabled is the same sentence. Two separate readings
    // of the same state would eventually disagree, and the one place a user looks for "can I print this
    // yet" would then contradict the button they are looking at.
    struct ChromaReadiness
    {
        std::string text;
        ImVec4      color;
        bool        ready = false; // nothing is stopping a bake
        bool        warn  = false; // said in the warning colour: a filter being tried, or colours out of reach
    };
    ChromaReadiness chroma_readiness(const TextureDisplacementLayer &layer) const;

    // Everything wrong with this layer, as sentences, worst first - empty when nothing is.
    //
    // The card shows none of them as text. A panel that explains itself in paragraphs is unreadable
    // after the first time and still there on the hundredth, so the explanations live in one mark in
    // the card's header: its tooltip is this list, and clicking it does whatever can be done about it.
    std::vector<std::string> chroma_problems(const TextureDisplacementLayer &layer) const;

    // The surface drawn in the colours the stack will print, over whatever neutral surface is there:
    // the live preview's displaced mesh before a bake, the volume's own mesh after one. Every triangle
    // takes the palette colour of the printed layer its centroid falls in (chroma_level_at()), which
    // is what the eye will see at that height - so the relief's terraces read as the picture, the walls
    // between them show the bands they cut through, and looking straight down gives the blended colours
    // the whole feature exists to produce.
    //
    // Nothing else in the application can show this: the colours are blends of translucent filaments
    // that no single filament can make, so they cannot be expressed as the per-triangle filament
    // assignment the 3D scene paints with. They exist only here and in the sliced preview.
    void rebuild_chroma_colors(const TextureDisplacementLayer &layer);
    bool render_chroma_colors(const TextureDisplacementLayer &layer, bool see_through);
    GLModel m_chroma_color_model;
    // The surface the overlay was built from. The mesh alone: the colours are not in it, so a change
    // to the stack costs a palette upload rather than a mesh rebuild.
    size_t  m_chroma_color_key = 0;
    bool                       m_show_chroma_colors = true;
    // Slicer view: the overlay draws each surface in the plain colour of the filament its layer prints
    // in, with no blending and no lamp. A view, not a setting, so it is not saved with the project.
    bool                       m_chroma_slicer_view = false;
    // Lights off: the overlay draws the print by its own glow, for a stack with a glow in the dark
    // filament in it. A view, like slicer view.
    bool                       m_chroma_lights_off = false;
    // The other thing the overlay can draw: how far the stack landed from the picture, per pixel.
    //
    // The card can only report one number for the whole picture, and "4.8 on average" does not say that
    // the sky is perfect and the one red roof is unreachable. This does, on the model, in the place the
    // user is looking - and it is what tells them where a retouch edit is worth making. Off by default:
    // it replaces the predicted colours, and those are what the overlay is normally for.
    bool                       m_show_chroma_error  = false;
    // The last solve's error image per slot, as a texture for the overlay shader and the card. Grey,
    // one byte per pixel, on the solve's own grid; see CHROMA_ERROR_IMAGE_FULL_SCALE_DE for the scale.
    std::array<std::unique_ptr<GLTexture>, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_error_tex;
    // What the solve predicts the print looks like, straight down, at the solve's own resolution: the
    // source the preview shader diffuses to get lateral scattering. Not the card's thumbnail, which is
    // 128 px and therefore already blurrier than the effect being added - a texel there is most of a
    // millimetre on a plate, and the scattering is a fraction of one.
    std::array<std::unique_ptr<GLTexture>, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_scatter_tex;
    // Whether the preview softens the picture the way the plastic will. A view, not a print setting,
    // so it lives here and not on the stack; on by default, because the softened picture is the honest
    // one and the hard-edged one promises detail the material cannot hold.
    bool m_show_chroma_scatter = true;

    // ---- The layered view ----
    //
    // The stack drawn as the stack of translucent sheets it is printed as: one quad per printed layer,
    // at that layer's own height in world space, cut back to the texels whose column reaches it, with
    // the blender compositing them in the order the light crosses them.
    //
    // It is a second view of the same stack and not a better one. The surface pass above composites the
    // whole column analytically at one point per fragment, which is exact and carries the lighting and
    // the walls; it has no geometry per layer, so the layers cannot be seen apart, cannot go out of
    // register as the view turns, and a swap bought one layer early looks like any other colour. This
    // can show all three, and in exchange it has nothing to light.
    //
    // Only a generated plate can be drawn this way: a printed layer is a horizontal slice of world
    // space, and that is a sheet over the picture only while the picture is a flat rectangle lying on
    // the bed. A picture painted onto somebody's model has the surface pass and nothing else.
    // Whether the pass below has everything it needs. Its own guards, split out because on_render has
    // to leave the plate's surface out of the frame *before* the pass runs, and a view that hid the
    // model and then failed to draw anything would leave nothing on screen at all.
    bool    chroma_layers_ready(const TextureDisplacementLayer &layer);
    bool    render_chroma_layers(const TextureDisplacementLayer &layer);
    // The one quad every sheet is drawn from, in world XY at z = 0, placed by the inverse of the
    // shader's own picture_uv() so the two chroma views line up texel for texel. Rebuilt only when
    // that placement changes, which is what m_chroma_sheet_key records.
    void    rebuild_chroma_sheet(const TextureDisplacementLayer &layer);
    GLModel m_chroma_sheet;
    size_t  m_chroma_sheet_key = 0;
    // Whether the layered view is on. Off by default: it replaces the plate's own surface in the frame,
    // so the model is hidden on the strength of a draw that has not happened yet, exactly as
    // m_chroma_see_through is.
    bool    m_show_chroma_layers = false;
    // Whether the layered view draws the solid backing behind the sheets. Off by default: the backing
    // is opaque at any real thickness, and an opaque sheet behind the stack hides the one thing this
    // view exists to show. See render_chroma_layers().
    bool    m_chroma_layers_backing = false;
    // The solve's height map per slot, at the solve's own resolution, as a grey texture: how far up the
    // relief each texel's column reaches. The same map the displacement is driven by, which is what
    // makes a sheet's edge land where the mesh's terrace does.
    std::array<std::unique_ptr<GLTexture>, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_chroma_level_tex;

    // Whether the plate is drawn as the translucent object it is, so that what stands behind it shows
    // through wherever the filament does not stop the light.
    //
    // It is a view of the print rather than a property of it, so it lives here and is not saved. Off by
    // default, and not only for the usual reason: a see-through pass has to *replace* the opaque surface
    // under it rather than cover it, which means hiding geometry on the strength of a later draw
    // succeeding. The condition that decides it (see on_render) therefore checks everything
    // render_chroma_colors() checks, and the default keeps the ordinary path untouched.
    //
    // Worth knowing before looking for the effect: a finished ChromaStack plate is opaque, by design
    // and in the physics (see CHROMA_TD_OPAQUE_FRACTION), so this shows through only in the thin
    // places - a clear filament's first layers, a plate that is almost all relief, or the stack part
    // way up as the layer slider walks it. That is also the only place a real print is see-through.
    bool m_chroma_see_through = false;

    // Whether the last preview run actually moved the surface it was given.
    //
    // A mesh coming back is not the same as the relief being in it: the pipeline refines and returns a
    // surface whether or not the layers have a height map to displace with, and a face that was
    // subdivided and then displaced by nothing is indistinguishable from the base mesh to everything
    // downstream. That is one of the four ways a ChromaStack plate ends up reading as a single flat
    // colour, and the only one that leaves a perfectly ordinary-looking preview behind, so it is
    // measured once per run rather than guessed at from the symptom (see chroma_problems()).
    bool m_preview_displaced = false;

    // Which of the shader's own quantities is drawn instead of the predicted colour, or 0 for the
    // colour itself. A preview that looks wrong cannot say why: the walk, the picture's placement and
    // the relief that reached the mesh all fail to the same flat wash, and these separate them. See
    // CHROMA_DBG_* in resources/shaders/*/chromastack.fs, which this indexes directly.
    int m_chroma_debug = 0;

    // The highest layer the preview draws the stack up to, or 0 for the finished print. A stack is
    // paid for one swap at a time and the finished picture does not say which swap bought what;
    // walking this up the stack does. Not saved: it is a way of looking at a solve, not part of one.
    int m_chroma_layer_limit = 0;

    // What the last solve of each slot reported, for the panel. Not saved: it is a property of the
    // solve, and a project is reopened with whatever height map the solve produced.
    struct ChromaReport
    {
        bool   valid = false;
        double mean  = 0.;
        double max   = 0.;
    };
    std::array<ChromaReport, TEXTURE_DISPLACEMENT_MAX_LAYERS>              m_chroma_report{};
    // What the last solve made of the picture: flat artwork or a photograph, with the colour count and
    // the flat-fill share behind the verdict. The solve already acts on this - a palette-exact picture
    // is never dithered and never resampled with blending - and this is what lets the card say so
    // rather than leaving a greyed-out Dither box with no reason beside it.
    std::array<ChromaPaletteReport, TEXTURE_DISPLACEMENT_MAX_LAYERS>       m_chroma_palette_report{};
    // Why the last solve of each slot came out as it did. Not saved: it is a measurement of a solve,
    // and a reopened project re-solves anyway.
    std::array<ChromaDiagnostics, TEXTURE_DISPLACEMENT_MAX_LAYERS>         m_chroma_diag{};
    // The slot whose chart is open, or -1.
    int                                                                    m_chroma_diag_slot = -1;
    // Which chart the Color analysis window draws: 0 hue against lightness, 1 the gamut diagram, which
    // is what it opens on.
    int m_chroma_diag_view = 1;
    // Whether the solve pulls lone texels down to their neighbours. A property of the printer rather
    // than of the picture, so it lives here and is not saved with the stack: a single-texel column is a
    // retraction and a string on any machine, and nothing on the plate is the width of one texel.
    bool                                                                   m_chroma_despike = false;
    // The predicted print, per slot: the palette colours the solve chose, as a panel thumbnail. The
    // 3D view cannot show this - the colours do not exist until the print swaps filament - so it is
    // the only place the user sees what the stack will actually produce.
    std::array<std::unique_ptr<GLTexture>, TEXTURE_DISPLACEMENT_MAX_LAYERS>  m_chroma_preview;
    // The source picture's thumbnail, beside the prediction, keyed by the image it was built from.
    std::array<std::unique_ptr<GLTexture>, TEXTURE_DISPLACEMENT_MAX_LAYERS>  m_chroma_source_thumb;
    std::array<const void *, TEXTURE_DISPLACEMENT_MAX_LAYERS>                m_chroma_source_key{};
    // The filter the source thumbnail was drawn under, so picking another redraws it.
    std::array<TextureAdjustments, TEXTURE_DISPLACEMENT_MAX_LAYERS>          m_chroma_source_adjust{};

    // Paint / Erase, from the panel. See get_left_button_state_type().
    bool m_erase_mode = false;
    // Per slot: whether the layer's card shows every setting or only Depth, Tile size and Rotation.
    // Panel state only, not saved with the project.
    std::array<bool, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_layer_expanded{};
    // The slider whose edit icon was just clicked, as its ImGui id, and the frame it was clicked on.
    // The row acts on it on the next frame - ImGui's keyboard-focus request only takes effect a frame
    // later - and clears it; the frame number is what retires a request whose row has gone off screen
    // in the meantime. Panel state only, not saved with the project.
    std::string m_slider_type_request;
    int         m_slider_type_request_frame = 0;

    // ---- The image-adjustment panel ----
    //
    // Brightness/contrast/sharpness/blur/hue over one layer's image, shown on the image itself and
    // updating as the sliders move. What it produces is not a set of layer parameters: it replaces the
    // layer's *image*, so the adjusted pixels feed the colour and the displacement together and a
    // brightness change moves the relief too (see TextureAdjustments).
    //
    // An ordinary floating window rather than a popup, and deliberately so. A popup dims the canvas
    // behind it and closes on any click outside itself, which between them make it impossible to watch the
    // relief change on the model - which is the whole point of adjusting the image here rather than in an
    // image editor. A window leaves the 3D view live, clickable and orbitable while the panel is open.
    void render_image_adjust_window(const ImVec2 &panel_min, const ImVec2 &panel_max);
    // Opens the panel for `layer`, decoding its image into m_adjust_source. Sliders never re-decode
    // the PNG.
    void open_image_adjust(const TextureDisplacementLayer &layer);
    // Reads `layer`'s stored image into the panel's source buffers and records which image it came from.
    // Called when the panel opens and again whenever the layer's image is swapped under it, which is why
    // it leaves the slider values alone. False when the image cannot be decoded.
    bool load_image_adjust_source(const TextureDisplacementLayer &layer);
    // Resolves the panel: writes the adjusted image into the user's texture library as a new file and
    // points `layer` at it, which is the only way an adjustment becomes permanent. Closes the panel.
    void commit_image_adjust(TextureDisplacementLayer &layer);
    // The same resolution for a ChromaStack picture: the adjusted image becomes a new picture in the
    // gallery and the layer is pointed at it, then the stack is re-solved against it. False when
    // nothing could be written, which leaves the panel open with the edit still live.
    bool chroma_commit_adjusted_picture(TextureDisplacementLayer &layer, const DecodedHeightTexture &adjusted);
    // Closes the panel and reverts the layer's live preview_adjust to identity, so every exit that is not
    // a commit - Cancel, the window's close button, the gizmo closing - leaves the layer as it was found.
    void close_image_adjust();
    // Collects a finished preview and starts one for the current slider values. One at a time, so a drag
    // coalesces into "whatever the sliders last said" instead of a queue of superseded frames.
    void update_image_adjust_preview();

    // Hands the sliders to the layer every frame the session is open, whether or not its window is drawn.
    // A relief layer takes them as its preview_adjust; a ChromaStack picture takes them as the input to
    // its solve (see chroma_live_adjust()), because its own image is the height map the solve wrote.
    void sync_image_adjust(TextureDisplacementLayer &layer);
    // Whether the adjust session is this layer's: slots are numbered per volume, so the volume it was
    // opened on is part of the answer, or one object's adjustment lands on another object's layer.
    bool adjust_session_on(const TextureDisplacementLayer &layer) const;

    int                m_adjust_slot = -1; // the layer the panel is open for; -1 when closed
    TextureAdjustments m_adjust;           // what the sliders currently say
    // What the layer's live preview_adjust was last set from, so a slider move can be told from a frame in
    // which nothing happened and only the former asks the displacement to be recomputed.
    TextureAdjustments m_adjust_applied;

    // The layer's image as it was when the panel opened, and a small copy of it. The sliders are applied
    // to the small copy for the live preview and to the full-size one exactly once, on commit. Measured on
    // a 1024x1024 with every knob engaged, a full-size pass costs 13-19 ms grayscale and 40-60 ms in
    // colour (130-190 ms at 2048 in colour) - far too much to repeat per slider frame. The same pass on a
    // 384 px copy is 3-4 ms / 9-12 ms, and that is all the preview box can show anyway.
    DecodedHeightTexture m_adjust_source;
    DecodedHeightTexture m_adjust_preview_source;
    // Which image_data the two buffers above were decoded from, so the panel can notice the layer's image
    // being swapped from the texture picker while it is open and re-read it. Compared, never dereferenced.
    const void          *m_adjust_source_image = nullptr;
    // And which volume the panel was opened on. Slot numbers are per volume, so without this a change of
    // selection would silently rebind the open panel to whichever layer happens to hold the same slot on
    // the newly selected object - a different image, under a panel the user opened for this one.
    size_t               m_adjust_volume_id = 0;
    // The preview image on screen, re-uploaded whenever a background pass finishes.
    std::unique_ptr<GLTexture> m_adjust_preview_tex;

    // The live preview runs on its own thread rather than on the UI thread or on the plater's job
    // worker. Not the UI thread because even the small pass is milliseconds and this runs while a slider
    // is being dragged; not the job worker because that is a single FIFO shared with Bake and the
    // displacement preview (see queue_preview_job()), where a per-frame image filter would sit behind -
    // and delay - multi-second mesh work.
    std::future<DecodedHeightTexture> m_adjust_preview_job;
    TextureAdjustments                m_adjust_preview_running; // what the in-flight pass is computing
    TextureAdjustments                m_adjust_preview_shown;   // what m_adjust_preview_tex holds
    bool                              m_adjust_preview_valid = false;
    // Drops the GPU copies of the layer's image so the next frame rebuilds them from the decode, which
    // is where the live adjustment is applied. Called whenever the panel moves or reverts it.
    void invalidate_adjust_textures();

    // Filters: a whole adjustment in one click, shown on the user's own picture.
    //
    // Five sliders say what to do to an image; a filter says what you want it to look like, which is the
    // question somebody who has just dropped a photograph onto a plate is actually asking. The reason it
    // works is that the choice is made by looking: each thumbnail is this picture under that filter, so
    // the decision needs no understanding of what contrast does to a palette of thirty colours.
    //
    // Only for a colour picture. On a relief layer the image is a height map, where saturation and hue
    // have nothing to turn and a "warmer" anything is meaningless.
    void rebuild_filter_thumbnails();
    std::vector<std::unique_ptr<GLTexture>> m_filter_thumbs;
    // Which image the thumbnails were built from, so they are rebuilt when the panel is pointed at
    // another picture and not once a frame. Compared, never dereferenced.
    const void                            *m_filter_thumb_source = nullptr;

    // "Adjust Texture" mode: instead of painting, dragging an on-canvas handle changes the active
    // layer's offset. The handle is a flat panel lying in the paint patch's own tangent plane
    // (a "pan" - drag anywhere on it for free 2D movement), plus two arrows along the patch's
    // own U/V axes that constrain the drag to just that one axis for precise nudging. Anchored to
    // the centroid/average-normal of the active layer's current paint patch (see
    // libslic3r::compute_layer_paint_anchor()), so nothing is drawn if it has nothing painted yet.
    //
    // NOTE: the drag direction/sign below is this session's best-effort reasoning about which way
    // the texture should appear to move as the handle is dragged - it could not be visually
    // confirmed while writing it (no way to render/see pixels in this environment), so it may
    // need a one-line sign flip once actually tested.
    bool update_adjust_anchor(); // recomputes m_adjust_anchor_pos/normal; false if nothing painted
    bool on_mouse_adjust_texture(const wxMouseEvent &mouse_event);
    void render_adjust_texture_gizmo();
    // Draws a small '+'/'-' next to the mouse over the 3D view while painting/selecting, so it is
    // obvious whether the next stroke adds paint (default) or erases it (Shift). Uses ImGui's
    // foreground draw list, so it must be called from inside the gizmo's ImGui frame.
    void render_paint_cursor_hint();
    // Mesh-local tangent-plane basis at m_adjust_anchor_normal: box_projection_axes(), so dragging
    // on-canvas maps consistently onto offset whichever face the anchor is on.
    void adjust_tangent_basis(Vec3f &u_axis, Vec3f &v_axis) const;

    // The plane a drag is measured against: the paint patch's anchor, lifted clear of the surface.
    // Deliberately *fixed* - independent of the layer's offset - so that moving the handle cannot
    // move the plane the handle's own motion is derived from, which would be a feedback loop.
    Vec3f adjust_plane_point() const;

    // Where the handle is actually drawn, in mesh-local coordinates. This is NOT just the patch's
    // centroid: the handle *represents the texture's placement*, so it has to travel as `offset`
    // changes. Pinning it to the centroid is why dragging it looked broken - the texture slid but
    // the handle stayed put. Undoing apply_uv_transform()'s scale and rotation turns the layer's
    // offset back into a displacement in mm within the patch's tangent plane, which is what gets
    // added to the anchor here. That is exactly consistent with the drag arithmetic in
    // on_mouse_adjust_texture(): the handle then tracks the cursor 1:1, and sits back on the anchor
    // precisely when offset is zero.
    Vec3f adjust_handle_center(const TextureDisplacementLayer &layer) const;

    // The layer painted by the active slot, or nullptr if that slot has no layer yet.
    TextureDisplacementLayer       *active_layer();
    const TextureDisplacementLayer *active_layer() const;

    // Recomputes m_preview_glmodel from the volume's current (unbaked) paint state, using the same
    // build_texture_displacement() algorithm as Bake. Called whenever the paint mask changes
    // (stroke end, layer switch, undo/redo reload, post-bake refresh) rather than every frame -
    // this is real mesh work (PNG sampling, vertex welding), not something to redo per paint stroke
    // drag sample or idle repaint. With several painted layers this can be slow, so the actual
    // computation runs in a background TextureDisplacementPreviewJob; this function only queues
    // it and returns immediately, and m_preview_glmodel is updated later when it completes.
    void rebuild_preview();
    // `alpha` < 1 draws it see-through (used while painting).
    void render_preview_mesh(float alpha = 1.f);

    // Alternate, GPU-only preview: perturbs shading normals from the active layer's height texture
    // instead of actually moving vertices, using the resources/shaders/*/texture_displacement_shaded.*
    // shader. Faster than the true-displacement preview (no CPU meshing at all - just a per-vertex
    // paint-weight buffer built at the same cadence as rebuild_preview()) but only shows the *active*
    // layer, and the relief it shows is a shading illusion, not real geometry - "Bake" always produces
    // the true, exact result either way.
    void rebuild_shaded_preview_mesh();
    void render_shaded_preview_mesh();

    // Feeds the active layer's painted patch + LSCM unwrap (if it's using that projection method)
    // into Plater's docked UV-editor pane and shows it, or hides the pane if the active layer
    // isn't using LSCM (or nothing is painted). Called whenever something that could change what
    // the pane should show happens: paint changes, layer switch, projection method change, bake,
    // and on shutdown (to hide it).
    void update_uv_editor();

    // Applies one island edit reported by the UV editor's drag/rotate gestures to the active layer.
    // Deltas are incremental (see UVEditorCanvas::IslandEditFn); `finished` ends the gesture, which
    // is when - and only when - the 3D preview is rebuilt, since doing that per mouse-move would
    // queue a mesh recompute for every pixel of a drag.
    void on_island_edited(int island, const Vec2f &offset_delta, float rotation_delta, float scale_factor, bool finished);
    // Applies a committed vertex/edge edit from the UV editor's Vertex/Edge modes: each entry is an
    // unwrapped-vertex index and its new raw-unwrap coordinate. Maps the unwrapped index to a mesh
    // vertex and stores a per-vertex UV override on the layer (see lscm_uv_overrides), then rebuilds the
    // preview so the baked geometry follows.
    void on_uv_vertex_edited(const std::vector<std::pair<int, Vec2f>> &edits);
    // UV-editor sub-element select mode, mirrored into the canvas: 0 = Island, 1 = Vertex, 2 = Edge.
    int  m_uv_select_mode = 0;
    // One affine per island (columns: x basis, y basis, translation), mapping the unwrap's raw mm
    // coordinates to texture UVs - the same type as UVEditorCanvas::IslandTransform, spelled out
    // here so this header needn't drag in wxGLCanvas/glad. Cheap to recompute (it is per *island*,
    // not per vertex), which is what lets an island drag update the pane without re-uploading a
    // single vertex.
    std::vector<Eigen::Matrix<float, 2, 3>> uv_editor_island_transforms(const TextureDisplacementLayer &layer);
    // Handles a toolbar command forwarded from the UV pane that needs the layer data the canvas
    // doesn't hold (average island scale, cut island). Takes the command as an int (a cast of
    // UVEditorCanvas::Command) so this header needn't pull in glad/wxGLCanvas via the canvas header.
    void on_uv_command(int cmd, float value);
    // Pane commands, queued by on_uv_command() and run from the panel render: pane clicks arrive in wx event
    // handlers, outside the 3D canvas's GL frame, and several of these rebuild GPU meshes.
    std::vector<std::pair<int, float>> m_uv_command_queue;
    void process_uv_commands();
    void run_uv_command(int cmd, float value);
    // Sends the UV editor pane what its controls show (see UVEditorCanvas::PaneState).
    void push_uv_pane_state();
    // The panel's view modes: 0 Normal, 1 Fast, 2 Checker, 3 Distortion. Shared by the View row and the pane's
    // background buttons, so both switch views the same way.
    void apply_view_mode(int mode);
    // The view on screen, numbered as apply_view_mode() takes it.
    int  view_mode() const;
    // Run once a frame, after the pane's commands: switches the view as m_island_view says.
    void             follow_island_highlight();
    IslandViewFollow m_island_view;
    // The pane header's thumbnail of the active layer's texture, rebuilt only when its image changes.
    static constexpr int       UV_THUMB_PX       = 64;
    const void                *m_uv_thumb_source = nullptr;
    std::vector<unsigned char> m_uv_thumb_rgb;
    // Splits one unwrap chart in two by marking the mesh edges that straddle the plane through its
    // 3D centroid, perpendicular to its longest axis, as seams (#17). The re-unwrap then separates it.
    void cut_island(TextureDisplacementLayer &layer, int chart);

    // Captures the current camera's right/up axes into the layer's projector (#6), transformed into
    // the volume's local space so the projection is stable as the object is later moved/rotated.
    void capture_view_projection(TextureDisplacementLayer &layer);

    // Manual seam marking (#9): a mode where clicking the model toggles the nearest mesh edge in the
    // active layer's lscm_seam_edges, so the unwrap can be cut exactly where the user wants - the
    // Blender "mark seam" workflow. Painting is suppressed while it is on.
    bool    m_seam_edit_mode = false;
    GLModel m_seam_glmodel; // the current seam edges, highlighted on the mesh
    bool    on_mouse_seam(const wxMouseEvent &mouse_event);
    void    toggle_seam_at(const Vec2d &mouse_pos);
    void    rebuild_seam_overlay();
    void    render_seam_overlay();
    // The mesh edge nearest the mouse, in the volume's own vertex indices, or {-1,-1} if the ray misses.
    // Factored out of toggle_seam_at() so the same pick can drive a live hover highlight (below) that
    // shows which edge a click would toggle - the "I don't know how it works" feedback the user hit.
    std::pair<int, int> seam_edge_at(const Vec2d &mouse_pos) const;
    std::pair<int, int> m_seam_hover_edge{ -1, -1 };
    // The vertex a click would pick in shortest-path mode, so the target is visible on hover the same
    // way the edge is in normal mode. -1 when nothing is under the cursor (or not in path mode).
    int                 m_seam_hover_vertex = -1;
    GLModel             m_seam_hover_glmodel;
    void                rebuild_seam_hover_overlay();

    // Shortest-path seam marking, for dense meshes where clicking every single triangle edge is
    // tedious: in this sub-mode a click picks the nearest vertex, and the next click marks every edge
    // on the shortest surface path between the two as a seam - so a whole seam line is drawn with two
    // clicks. The end vertex becomes the next start, so a multi-segment seam chains click by click.
    bool    m_seam_path_mode   = false;
    int     m_seam_path_anchor = -1;      // mesh vertex the path starts from, or -1
    GLModel m_seam_anchor_glmodel;        // the anchor's incident edges, highlighted
    int     seam_vertex_at(const Vec2d &mouse_pos) const;    // nearest mesh vertex under the cursor
    void    mark_seam_path(int v_from, int v_to);            // seam every edge on the shortest path
    void    rebuild_seam_anchor_overlay();
    // Set while an island gesture is in flight, so the undo snapshot is taken once at the start of
    // the drag (capturing the state *before* it) rather than on every motion event.
    bool m_island_drag_active = false;

    // Which of the up to TEXTURE_DISPLACEMENT_MAX_LAYERS paint masks the brush currently writes
    // into. Always a valid slot index (0 by default) so the base class's per-volume selector
    // machinery always has something to work with, even before any texture has been added -
    // painting into a slot with no texture assigned is harmless, it just has no visible/bake
    // effect until a texture is added to that slot.
    int  m_active_layer_slot = 0;
    // Set when m_triangle_selectors could not be loaded from the stored paint masks, because a mask
    // was recorded against a different topology: TriangleSelector::deserialize() rejects that and
    // returns without a word, leaving the selector empty even though the mask is not. While this is
    // set, an *empty* selector says nothing about the paint, so update_model_object() must not flush
    // one back - serializing it over the mask destroys the user's paint for good, and the bake then
    // reports "nothing is painted" about the data the flush had just deleted.
    //
    // Deliberately not a blanket refusal to flush: once the user paints, the selector holds real
    // content again and writing it back is exactly right - it replaces the unusable mask with one
    // recorded against the current mesh. So only the empty-over-non-empty case is held back.
    bool m_selectors_stale = false;
    bool m_bake_in_progress  = false;

    // When set, the true-displacement geometry is rebuilt on every parameter change (live), instead of
    // only once the slider being dragged is released. On by default so painting/added textures show
    // straight away without needing to nudge a slider first.
    bool m_auto_update = true;

    // Subdivision is now count-based (split the whole mesh 1..5 times) rather than a target edge
    // length, and is previewed as a wireframe before it is committed: nothing is written to the model
    // until "Apply". While previewing, the would-be subdivided mesh is drawn as a wireframe overlay so
    // the added density is visible; "Done" ends the preview without touching the model. The normal
    // "Show mesh wireframe" toggle is left alone, so a wireframe the user already had on stays on.
    // 0 is a real value meaning "no subdivision": it previews nothing and Apply is a no-op. Apply
    // snaps the slider back to it, because each pass quadruples the triangle count - leaving the
    // count where it was would immediately re-preview N more passes on top of the mesh that was just
    // committed, i.e. the most expensive thing the panel can do, on every Apply.
    int     m_subdivide_count         = 1;
    bool    m_subdivide_editing       = false;
    int     m_subdivide_preview_tris  = -1; // triangle count of the previewed result, shown in the panel
    GLModel m_subdivide_preview_glmodel;
    void    rebuild_subdivide_preview();
    void    render_subdivide_preview();

    // Adaptive subdivision: refine only the painted area, down to a target edge length, via
    // conformal longest-edge bisection (subdivide_mesh_adaptive()). Unlike the count-based uniform
    // path it does not touch the unpainted rest of the model, and - because it is driven by the paint
    // - it can carry that paint forward across the topology change (children of a painted triangle
    // are painted), so the region survives the subdivision instead of being dropped.
    bool  m_subdivide_adaptive   = false;
    float m_subdivide_target_mm  = 0.f; // 0 = not yet seeded; filled from the mesh on first show
    // Feature-adaptive sub-mode: put the triangles where the *displaced surface* bends (texture
    // curvature) rather than spreading them evenly. `detail_mm` is the chord-error tolerance ("Detail"
    // slider: how far the true surface may sit off the flat triangle before it is split); the target
    // above stays in play as a coarse baseline ("Max edge"), and `min_edge_mm` is the hard floor
    // ("Min edge"). See subdivide_mesh_adaptive().
    bool  m_subdivide_feature     = false;
    float m_subdivide_detail_mm   = 0.05f;
    float m_subdivide_min_edge_mm = 0.1f;
    // Edge length the band straddling the paint's boundary is refined to (0 = leave it alone). Applies
    // in both adaptive sub-modes, because it is not a texture-detail criterion: the bake steps the
    // surface from full displacement to zero across that boundary whatever the texture is doing, and
    // the chord-error test cannot see that step at all - its sampler has no per-point paint test, so
    // just outside the paint it goes on reporting the same smooth height field. Without this the
    // transition keeps the input's density and the rim of an unpainted island comes out as a ring of
    // large, steeply tilted triangles. See collect_paint_region() and subdivide_mesh_adaptive().
    float m_subdivide_border_mm   = 0.4f;
    // Edge length triangles straddling a *colour* boundary are refined to (0 = ignore colour). Its own
    // control rather than a share of "Detail (mm)" because the two measure different things: Detail is
    // a chord error in mm of surface deviation, this is a triangle size in mm along a step the chord
    // test cannot see at all - the height field is perfectly smooth across a change of filament, so
    // without this a colour boundary lands on whatever triangles the relief happened to need, which on
    // a flat surface is none. Only ever costs anything where a boundary actually runs.
    float m_subdivide_color_mm    = 0.3f;
    // How many thousand triangles refinement may *add* (the mesh's own count is added on before it is
    // passed as subdivide_mesh_adaptive()'s absolute cap, so the control still means something on a
    // dense model). Refinement is worst-error-first, so hitting the budget still yields the best mesh
    // that many triangles can buy - and it is what keeps a fine "Detail" over a noisy texture from
    // turning into an out-of-memory, or an unrenderable preview wireframe.
    //
    // The default used to be 1500 (i.e. +1.5 M triangles), which is what made Standard mode's Bake
    // take minutes: every stage after the subdivision - the displacement itself, the convex hull, the
    // GLModel upload, and the re-slice changed_object() triggers - then runs on a mesh two orders of
    // magnitude denser than the input. 750k is still far finer than any FDM nozzle resolves at the
    // 0.02 mm detail tolerance Standard uses, and the slider goes to 2000 for anyone who wants more.
    int   m_subdivide_budget_k    = 750;
    void  subdivide_model_adaptive();
    // Fills `region` (per current-mesh triangle, a REFINE_* bitmask) from the union of every layer's
    // painted area plus the band straddling its edge. If `paint` is non-null, also fills the per-layer
    // coverage map the subdivision carries forward - the expensive half, skipped by the live preview,
    // which only needs the region. Returns false when nothing is painted at all.
    static bool collect_paint_region(const TriangleMesh &mesh, const TextureDisplacementFacetsData &facets,
                                     std::vector<uint8_t> &region,
                                     std::array<LayerPaintMap, TEXTURE_DISPLACEMENT_MAX_LAYERS> *paint);

    // Runs the volume's TextureDisplacementOptions smoothing over the *already committed* geometry,
    // restricted to the painted area. The same settings are folded into Preview/Bake automatically;
    // this is the escape hatch for relief that has already been baked in, where there is no
    // displacement pass left to attach them to. Topology-preserving, so unlike subdivide and remesh it
    // keeps every paint channel - including texture displacement - exactly as it was.
    void  smooth_model();

    // Isotropic remeshing (CGAL) to even out wildly varying triangle sizes so displacement has a
    // consistent density to work with. Target edge length in mm; 0 means "not yet initialised", filled
    // with the mesh's mean edge length the first time the control is shown. Like subdivide, it replaces
    // the geometry, but unlike subdivide it keeps every paint channel: prepare_mesh() carries the
    // texture-displacement masks across spatially, which is also what lets Standard mode remesh *after*
    // the user has painted.
    float m_remesh_target_edge_mm = 0.f;
    // Dihedral angle above which an edge counts as a hard feature and is held fixed by the remesher.
    // Off by default would round every sharp edge off, so this is on; 0 disables the protection.
    float m_remesh_sharp_angle_deg   = 40.f;
    bool  m_remesh_keep_sharp_edges  = true;
    void  remesh_model();

    // ---- Bake stage debug view ----
    //
    // A bake is a chain of stages that each rewrite the whole mesh, so when the result looks wrong the
    // only useful question is which stage made it wrong. "Capture stages" runs the same recipe Bake
    // runs, keeps every intermediate mesh, and draws the selected one through the ordinary
    // true-displacement preview - so this needs no rendering code of its own.
    //
    // The run commits nothing: TextureDisplacementDebugJob never touches the Model.
    std::vector<BakeStageSnapshot> m_debug_stages;
    // Which stage is on screen. -1 means the debug view is off and the live preview owns
    // m_preview_glmodel again; rebuild_preview() checks this before replacing it.
    int  m_debug_stage          = -1;
    bool m_debug_in_progress    = false;
    // The open / non-manifold counts come from a sort over every half-edge, which on a multi-million
    // triangle stage costs more than the stage did. On by default because a stage that tore the mesh
    // is exactly what this exists to find.
    bool m_debug_check_topology = true;

    // World-millimetre area of everything painted on `mv`, cached on the mesh and the paint generation:
    // it is what the refinement has to cover, so it is what says whether a budget can pay for a
    // resolution. 0 when nothing is painted.
    double painted_area_mm2(const ModelVolume &mv);
    double      m_painted_area_mm2 = 0.;
    std::string m_painted_area_key;
    // Triangles the refinement needs to reach `edge_mm` over that area. Bisection converges to four of
    // them to a square of the target edge - measured within 3% on a test model over a 5x range of
    // resolutions - but the real count depends on the shape of the triangles it starts from, so this
    // is only ever used to say a budget is clearly too small, never as a promise of what will come out.
    size_t estimated_refined_triangles(const ModelVolume &mv, float edge_mm);

    // The default pipeline's automatic resolution/budget for the volume, cached on what it depends on.
    const V2Resolution &v2_recommendation(const ModelVolume &mv);
    V2Resolution        m_v2_rec;
    std::string         m_v2_rec_key;

    // Queues the capture run. Uses Standard mode's recipe (remesh, refine, displace) unless Pro mode
    // has already prepared the mesh or the experimental pipeline is on, either of which has nothing
    // to prepare.
    void run_stage_debug();
    // Puts stage `index` on screen. A stage over the memory cap has counts but no geometry and is
    // skipped.
    void show_debug_stage(int index);
    // Drops the captured stages and hands m_preview_glmodel back to the live preview.
    void exit_debug_view();
    // The panel: capture button, stage list, and what each stage produced.
    void render_debug_stage_panel(ModelVolume *mv);

    // Live, pre-bake preview of the true displaced geometry (built by the same algorithm Bake
    // uses). Empty/uninitialized whenever nothing is painted yet, in which case the gizmo falls
    // back to the standard paint-mask overlay like every other painting gizmo.
    GLModel m_preview_glmodel;
    // Set while a layer parameter slider has changed since the last rebuild_preview() call but the
    // mouse button driving the drag hasn't been released yet - see on_render_input_window().
    bool m_preview_params_dirty = false;

    // See rebuild_shaded_preview_mesh()/render_shaded_preview_mesh(). Off by default: the Normal
    // (true-displacement) view shows the real geometry Bake will produce, across every layer, so it is
    // the honest first impression. The cheap, instant-updating Fast view is one click away in the View
    // row for painting on a heavy model.
    bool    m_use_shaded_preview = false;
    // Set from the UV editor's per-move island edits instead of rebuilding the (potentially large) shaded
    // mesh synchronously inside that mouse handler - doing the rebuild there stalled both the UV pane
    // and the 3D view. The rebuild is instead coalesced to once per 3D frame (render_painter_gizmo).
    bool    m_shaded_preview_dirty = false;
    GLModel m_shaded_preview_glmodel;

    // Translucent tint over the active layer's painted triangles: the paint feedback over a preview (see
    // render_painter_gizmo()). Cheap (the painted patch only), translucent so the preview shows through,
    // and rebuilt live during a stroke.
    GLModel m_paint_overlay_glmodel;
    // The islands selected in the UV editor, tinted on the model so the pane's selection can be seen
    // in place. Rebuilt whenever the pane's selection differs from the one it was built for.
    GLModel          m_island_overlay_glmodel;
    std::vector<int> m_island_overlay_selection;
    // The pane's selection while the overlay applies - the pane open over an unwrapped LSCM layer - else null.
    const std::vector<int> *island_highlight_selection();
    void             rebuild_island_overlay(const std::vector<int> &selection);
    void             render_island_overlay();
    // Set on every paint event, cleared when the overlay is rebuilt in render_painter_gizmo(). Kept
    // separate from m_shaded_preview_dirty so a stroke refreshes only the small painted patch per frame,
    bool    m_paint_overlay_dirty = false;
    void    rebuild_paint_overlay();
    void    render_paint_overlay(GLModel &overlay);
    // Every *other* layer's paint, muted, so all layers stay visible while one is edited. Rebuilt only when that
    // paint, the active layer or the preview it is lifted onto changes (m_other_paint_key).
    GLModel     m_other_paint_glmodel;
    std::string m_other_paint_key;
    void        rebuild_other_paint_overlay();
    // The model's colour paint, drawn over the surface so the colours a bake wrote stay visible - the
    // canvas draws no volume while a paint gizmo is open, and the selectors hold only displacement paint.
    // Left out wherever the preview on screen shows paint of its own (`whole_stack`: every layer's, as the
    // Normal preview does; otherwise the active layer's), since an opaque overlay there would hide that
    // preview. Only while a layer colours: it is the colour workflow's result, and every other paint gizmo
    // shows the model neutral.
    //
    // Two levels: the paint's sub-triangles, which take a selector over the whole mesh and change only with
    // the paint itself, and the part drawn, which follows every flushed stroke.
    PaintedColors m_painted_colors;
    std::string   m_painted_colors_key;
    GLModel       m_painted_colors_glmodel;
    std::string   m_painted_colors_drawn_key;
    std::vector<std::pair<int, std::pair<size_t, size_t>>> m_painted_colors_runs; // filament state, index range
    void          rebuild_painted_colors(bool whole_stack);
    // False when there was nothing to draw.
    bool          render_painted_colors(bool whole_stack);
    // Whether render_shaded_preview_mesh() would actually draw something. Checked before the real volume
    // is hidden: with no layer, no texture or no shader the shaded path draws nothing, and hiding the
    // volume for it left the model invisible.
    bool    shaded_preview_ready() const;
    // Whether the current displacement mesh carries a precomputed per-vertex uv (LSCM) that the shader
    // should sample at directly, rather than projecting in-shader. Set by rebuild_shaded_preview_mesh().
    bool    m_shaded_preview_uses_vertex_uv = false;
    // The projection frame handed to the preview shader, captured when the mesh is built. Cylindrical and
    // Spherical are reconstructed in the fragment shader (there is no per-vertex uv for them) and wrap
    // around the whole patch, which no fragment can work out for itself. See layer_projection_frame().
    int   m_shaded_projection_mode = 0;
    Vec3f m_shaded_patch_center    = Vec3f::Zero();
    Vec3f m_shaded_patch_axis      = Vec3f::UnitZ();
    // The palette the fast preview matches each fragment against, captured with its mesh. Empty when the
    // active layer is not colouring, which is what tells the shader to fall back to the model's own
    // colour. Every entry carries the colour it prints in, so drawing it needs nothing else.
    std::vector<PaletteEntry> m_shaded_preview_palette;

    // GPU island drag: while an island is dragged in the UV editor, the displacement mesh is baked once (with
    // the dragged island's vertices flagged, v_normal.y = 1) and then moved purely through the shader's
    // island_delta uniform - one uniform update per mouse move, no rebuild - so it tracks the cursor
    // as smoothly as Adjust placement. m_shaded_active_chart is the dragged island (or -1);
    // m_shaded_active_face flags the dragged islands' *triangles*, indexed by painted-patch face;
    // m_shaded_baked_active_xf is that island's placement baked into the current mesh, against which the
    // live delta is measured; m_shaded_island_delta is the resulting final-uv-space affine handed to the
    // shader (identity except mid-drag).
    //
    // Per triangle rather than per vertex deliberately: a seam vertex belongs to every chart touching
    // it, so flagging the dragged chart's base vertices also flagged the corners its neighbours use.
    // island_active is an interpolated varying, so those neighbouring triangles then had island_delta
    // applied too - dragging one island moved every adjacent island's texture while the editor, which
    // is per chart, correctly moved only the one. A triangle belongs to exactly one chart.
    int                        m_shaded_active_chart = -1;
    std::vector<uint8_t>       m_shaded_active_face;
    Eigen::Matrix<float, 2, 3> m_shaded_baked_active_xf = Eigen::Matrix<float, 2, 3>::Identity();
    Eigen::Matrix<float, 2, 3> m_shaded_island_delta    = Eigen::Matrix<float, 2, 3>::Identity();
    // Flags `charts`' triangles in m_shaded_active_face, sized to `patch_face_count` (the painted patch
    // the displacement mesh is being built from). Cleared if the unwrap carries no face map.
    void                       compute_shaded_active_faces(const std::vector<int> &charts, size_t patch_face_count);

    // The set of islands the current UV-editor drag moves together: the pane's multi-selection unioned
    // with each selected island's join group (see build_island_move_set()). Populated at drag start and
    // cleared when it finishes. A move applies the same offset to every island in it; rotate/scale act
    // only on the primary. Empty when no move drag is in flight.
    std::vector<int> m_island_move_set;
    // All islands that must move with `primary`: the pane's multi-selection plus, for each of those, the
    // charts sharing its join group in `layer`. Always contains `primary`.
    std::vector<int> build_island_move_set(const TextureDisplacementLayer &layer, int primary) const;
    // The join-group id of chart `c`: its explicit entry in `groups`, or `c` itself (its own singleton)
    // when unset. Two charts move together iff this matches.
    static int       island_group_of(const std::vector<int> &groups, int c);
    // Merges chart `b`'s join group into chart `a`'s (materialising `groups` to `chart_count` first).
    static void      join_island_groups(std::vector<int> &groups, int a, int b, int chart_count);
    // Final per-vertex texture uv for the projections the shader can't reconstruct itself - LSCM (an
    // unwrap), ModelUV (the model's own channel) and ViewProjected (a projector plane the shader
    // doesn't know). One entry per patch/base vertex, already through apply_uv_transform(). Empty for
    // Triplanar/Cylindrical/Spherical, which the shader projects on its own. Shared by the shaded
    // preview and the UV-check overlay.
    //
    // `patch_source` maps each patch triangle back to its base-mesh triangle
    // (TriangleSelector::get_facets_strict()'s out_source). Only ModelUV needs it - its channel is per
    // base triangle - and without it a ModelUV layer reports no uvs and the preview falls back.
    std::vector<Vec2f> compute_layer_vertex_uvs(const indexed_triangle_set &patch,
                                                const TextureDisplacementLayer &layer,
                                                const std::vector<int> *patch_source = nullptr) const;
    // The same, but three UVs per patch triangle (corner 0..2 of triangle i at 3i..3i+2). This is what
    // the flat, unshared-vertex preview meshes actually want: under LSCM a seam vertex has a different
    // UV in each island it borders, so collapsing to one per vertex handed a triangle at an unjoined
    // seam its neighbour's placement - one visibly skewed triangle per face. Every other projection is
    // single-valued per point, so there a corner's UV is just its vertex's.
    std::vector<Vec2f> compute_layer_corner_uvs(const indexed_triangle_set &patch,
                                                const TextureDisplacementLayer &layer,
                                                const std::vector<int> *patch_source = nullptr) const;
    // The model's own channel over `local_patch`, already through apply_uv_transform() - three per
    // patch triangle. Empty when the volume has no channel, or when `patch_source` is missing. Shared
    // by the two functions above so the per-vertex and per-corner forms can never disagree.
    std::vector<Vec2f> model_uv_corners(const indexed_triangle_set &local_patch,
                                        const TextureDisplacementLayer &layer,
                                        const std::vector<int> *patch_source) const;
    // The in-shader projection for `layer` (0 Triplanar, 1 Cylindrical, 2 Spherical) plus, for the two
    // wrapping ones, the patch centroid and cylinder axis they wrap around - in the texture frame the
    // shaders project in. Taken from the bake's own texture_displacement_patch_frame(), so a preview
    // can never wrap around a different centre, or pick a different axis, than the bake will.
    int layer_projection_frame(const indexed_triangle_set &local_patch, const TextureDisplacementLayer &layer,
                               Vec3f &center, Vec3f &axis) const;
    // `patch` with its vertices moved into world millimetres - the space the bake maps the texture in
    // (see build_texture_displacement()). Returned by value because the caller usually still needs the
    // original: the patch doubles as render geometry, which is drawn through the volume's own matrix.
    indexed_triangle_set patch_in_world(const indexed_triangle_set &patch) const;

    // UV-check overlay drawn over the painted patch to sanity-check the unwrap (#13/#14). Built by
    // rebuild_uvcheck_mesh(), drawn by render_uvcheck_mesh() with the "texture_displacement_uvcheck"
    // shader. Checker works for any projection; Distortion needs the per-vertex LSCM uv.
    enum class UVCheckMode { None, Checker, Distortion };
    UVCheckMode m_uv_check_mode = UVCheckMode::None;
    GLModel     m_uvcheck_glmodel;
    bool        m_uvcheck_uses_vertex_uv = false;
    // As m_shaded_projection_mode and friends, for the Checker overlay.
    int         m_uvcheck_projection_mode = 0;
    Vec3f       m_uvcheck_patch_center    = Vec3f::Zero();
    Vec3f       m_uvcheck_patch_axis      = Vec3f::UnitZ();
    void rebuild_uvcheck_mesh();
    void render_uvcheck_mesh();

    // The UV editor pane is opened only on the user's explicit request (this toggle in the panel),
    // never automatically just because a patch exists - auto-popping it whenever there was "a
    // selection to process" is exactly what the user asked to stop. update_uv_editor() keeps the pane
    // hidden unless this is set. Reset on gizmo shutdown so reopening the gizmo doesn't reopen the pane.
    bool m_show_uv_editor = false;
    // The unwrap is expensive, so it is recomputed only when the user explicitly asks for it (the
    // "Unwrap" button), not on every paint stroke or slider nudge. This is set by that button and
    // consumed by the next update_uv_editor() call, which is the only path that re-solves the unwrap;
    // every other call merely refreshes the cheap per-island affine transforms over the existing one.
    bool m_uv_unwrap_pending = false;
    // Set alongside m_uv_unwrap_pending only by the Unwrap button, so the connected-net auto-layout runs
    // on a genuine re-unwrap but not on a refresh re-solve (a vertex-edit commit or undo), which must
    // leave island placements untouched.
    bool m_uv_apply_connected_net = false;
    // Signature of the per-vertex UV overrides last reflected in the pane. When it changes without the
    // user pressing Unwrap - a vertex/edge edit committing, or an undo/redo reverting one - the pane
    // is re-solved so its geometry follows, even though a plain edit otherwise never re-solves (#Feat2).
    size_t m_uv_overrides_sig = 0;
    // What the UV pane's background currently holds, so update_uv_editor() only re-uploads it when the
    // choice actually changes (the height texture is large; re-sending it every stroke would be waste).
    enum class UVBackground { None, Height, Checker };
    UVBackground m_uv_editor_bg = UVBackground::None;
    float        m_uv_editor_bg_smoothing = -1.f; // smoothing the height backdrop was uploaded at
    TextureAdjustments m_uv_editor_bg_adjust;        // and the live image adjustment it was uploaded at
    const void  *m_uv_editor_bg_image     = nullptr; // the layer image it was uploaded from
    // Per-chart distortion heatmap colour for the UV pane (#7/#14), computed once when the unwrap is
    // re-solved (relative stretch doesn't change when islands are merely moved), fed to the canvas only
    // while the Distortion check mode is on. Empty otherwise.
    std::vector<ColorRGBA> m_uv_editor_distortion_colors;
    void                   compute_uv_editor_distortion_colors(const indexed_triangle_set &patch);

    // Plain triangle-edge overlay on the mesh (#8), toggled independently of the check modes.
    bool    m_wireframe_overlay = false;
    GLModel m_wireframe_overlay_glmodel;
    size_t  m_wireframe_overlay_vcount = 0; // topology signature, so it rebuilds only on a real change
    void rebuild_wireframe_overlay();       // from the base mesh (shaded/paint mode)
    void build_wireframe_from_its(const indexed_triangle_set &its); // from an explicit mesh, no early-out
    void refresh_wireframe();               // pick base vs displaced source for the current view
    void render_wireframe_overlay();
    // The displaced preview geometry the last preview job produced, kept so the wireframe overlay can be
    // drawn on the raised surface actually shown in the true-displacement view (#: "wireframe in real mode").
    indexed_triangle_set m_preview_its;
    // Raised on every rebuild_preview() call; a background TextureDisplacementPreviewJob's result
    // is only applied if this hasn't moved on since the job was queued (see rebuild_preview()),
    // so a burst of edits can't have an earlier, now-stale job clobber a later one's result.
    //
    // Shared with the worker thread (hence the atomic) so a running job can notice mid-computation
    // that it has been superseded and abort, instead of running to completion for a result that will
    // only be discarded on arrival.
    std::shared_ptr<std::atomic<uint64_t>> m_preview_generation = std::make_shared<std::atomic<uint64_t>>(0);
    // At most one preview job is ever queued. The UI job worker is a single FIFO queue shared with
    // Bake (and with arrange/orient/send), and rebuild_preview() is called on every stroke end, every
    // slider release and - with "Auto update" on - every frame of a slider drag. Queuing one full
    // displacement per call built a backlog that took minutes to drain: the preview appeared frozen,
    // and a Bake pressed afterwards sat behind the whole queue. So a request made while a job is in
    // flight is recorded here and issued once that job settles, collapsing any number of edits into a
    // single follow-up run.
    bool m_preview_job_running = false;
    bool m_preview_job_pending = false;
    void queue_preview_job();

    // Per-slot GPU thumbnail cache for the layer list panel, each keyed by the image_data it was built from
    // (see get_layer_thumbnail()). Held weakly rather than by address, as decode_height_texture()'s cache is:
    // an image freed and replaced by another at the same address must not pass for it.
    std::array<std::unique_ptr<GLTexture>, TEXTURE_DISPLACEMENT_MAX_LAYERS>                       m_thumbnails;
    std::array<std::weak_ptr<const std::vector<unsigned char>>, TEXTURE_DISPLACEMENT_MAX_LAYERS> m_thumbnail_source;
    // The smoothing each cached thumbnail was built at, so a smoothing change re-uploads it.
    std::array<float, TEXTURE_DISPLACEMENT_MAX_LAYERS>                                            m_thumbnail_smoothing{};

    // Full-resolution height texture for the preview shader, keyed the same way (see
    // get_layer_height_texture()). A smoothing change re-uploads it, so the fast preview shows the
    // blur the bake will apply.
    std::unique_ptr<GLTexture>                      m_height_tex;
    std::weak_ptr<const std::vector<unsigned char>> m_height_tex_source;
    float                                           m_height_tex_smoothing = -1.f;

    // The same, for the layer's *colour*, which the fast preview quantizes per fragment so it shows
    // the image at texel resolution rather than at the mesh's. Null for a grayscale texture.
    std::unique_ptr<GLTexture>                      m_color_tex;
    std::weak_ptr<const std::vector<unsigned char>> m_color_tex_source;
    float                                           m_color_tex_smoothing = -1.f;

    // Library textures the picker has shown at least once, keyed by file path (see LibraryTexture).
    std::map<std::string, LibraryTexture> m_library_textures;
    // Generation of the library the above were cached against; a change clears them.
    uint64_t                              m_library_generation = 0;

    // Everything the *unwrap* depends on. update_uv_editor() runs from rebuild_preview(), i.e. on
    // every stroke end and every slider release - but depth/tiling/rotation/offset/blend change
    // none of this, so re-extracting the patch and re-solving on those edits would be pure waste.
    // Held as the real values rather than a hash: TriangleSplittingData has an exact operator==, so
    // there is no reason to accept a hash's (however unlikely) chance of showing a stale unwrap.
    struct UVEditorState
    {
        int                                     slot       = -1;
        const void                             *image_data = nullptr;
        float                                   seam_angle = -1.f;
        float                                   padding    = -2.f;
        TriangleSelector::TriangleSplittingData facets;
        // Manual/auto seam edges also change the unwrap, so a change here must force a re-solve just
        // like the facets do (marking a seam leaves the paint mask untouched).
        std::vector<std::pair<int, int>>        seam_edges;

        bool operator==(const UVEditorState &other) const
        {
            return slot == other.slot && image_data == other.image_data && seam_angle == other.seam_angle &&
                   padding == other.padding && facets == other.facets && seam_edges == other.seam_edges;
        }
    };
    UVEditorState m_uv_editor_state;
    // Bounds of the UVs last handed to the pane, purely so the panel can show where the unwrap
    // actually landed - it is packed in mm and then divided by the tile size, so it is easy for it
    // to end up far outside the texture's first tile without any of that being visible.
    Vec2f m_uv_editor_bbox_min = Vec2f::Zero();
    Vec2f m_uv_editor_bbox_max = Vec2f::Zero();
    // The unwrap m_uv_editor_state produced, kept so that changing tiling/rotation/offset only costs
    // re-running apply_uv_transform() over it, not another extraction and solve.
    PatchUnwrap m_uv_editor_unwrap;

    // When set, the panel is a free-floating window the user can drag anywhere (with a title bar to
    // grab), instead of being pinned to the right of the gizmo toolbar. Kept in the application
    // config rather than in the project: it describes the user's window, not the model, so opening
    // someone else's project must not move their panel.
    bool m_undocked = false;
    // The config key behind m_undocked.
    static constexpr const char *UNDOCKED_CONFIG_KEY = "texture_displacement_panel_undocked";
    // Where the panel is drawn: in a window of its own (the default), which can go anywhere, a second
    // screen included, so the panel never covers the model being painted; or over the 3D view.
    enum class PanelPlace
    {
        Overlay = 0,
        Window  = 2,
    };
    PanelPlace m_panel_place = PanelPlace::Overlay;
    static constexpr const char *PANEL_PLACE_CONFIG_KEY = "texture_tool_panel_place";
    // True while the panel is being drawn into its window rather than over the 3D view.
    bool m_rendering_in_window = false;
    wxWeakRef<ImGuiPanelFrame> m_panel_frame;
    // The window is being made, after the frame that asked for it.
    bool m_panel_host_pending = false;
    // The host the panel is drawn into this frame, shown. Null while the window is still being made,
    // and the panel is then drawn over the 3D view for that frame.
    ImGuiPanelHost *panel_window();
    // The panel's fixed content width: every row is laid out against it.
    float panel_width() const;
    void  set_panel_place(PanelPlace place);
    // One frame of the panel into `host`, filling its height, and the host told how wide the panel was.
    void  draw_panel_in(ImGuiPanelHost *host, float height);
    void  make_panel_frame();

private:

    // Smooth scrolling for a child window, called inside it: the panel body (everything between the header
    // and the pinned Bake footer) and the texture library's grid. ImGui jumps a fixed number of lines per
    // wheel notch, which on tall layer cards reads as a hard jolt rather than a scroll. The child sets
    // ImGuiWindowFlags_NoScrollWithMouse, and the wheel moves `target` instead; the real scroll is eased
    // toward it over the following frames. `applied` is what the easing wrote last frame, <0 until the
    // first one.
    void  ease_wheel_scroll(float &target, float &applied);
    float m_panel_scroll_target  = 0.f;
    float m_panel_scroll_applied = -1.f;
    // Last frame's body content height and footer height. The body is a child window that has to be
    // given its height before its content is laid out, so it is sized from the previous frame: as tall
    // as its content, capped so the footer still fits above the bottom of the canvas.
    float m_panel_body_h   = 0.f;
    float m_panel_footer_h = 0.f;

    // See the "Adjust Texture" block of private methods above.
    bool  m_adjust_texture_mode      = false;
    bool  m_adjust_anchor_valid      = false;
    Vec3f m_adjust_anchor_pos        = Vec3f::Zero();  // mesh-local
    Vec3f m_adjust_anchor_normal     = Vec3f::UnitZ(); // mesh-local

    // Pan: free drag anywhere on the flat panel, moves offset along both axes. AxisU/AxisV: drag
    // the corresponding arrow, moves offset along only that one axis.
    enum class AdjustHandle { None, Pan, AxisU, AxisV };
    AdjustHandle m_adjust_drag_handle       = AdjustHandle::None;
    Vec2f        m_adjust_drag_start_offset = Vec2f::Zero();
    // Anchor-relative planar position (see project_planar()) of the point under the mouse at the
    // moment the current drag started; every subsequent frame's delta is measured against this,
    // rather than accumulated frame-to-frame, to avoid drift.
    Vec2f m_adjust_drag_start_planar = Vec2f::Zero();

    // Lazily-built unit quad (the pan panel) and unit line-with-arrowhead (reused, rotated, for
    // both the U and V axis arrows), transformed into place at render time.
    GLModel m_adjust_panel_glmodel;
    GLModel m_adjust_arrow_glmodel;

    std::map<std::string, wxString> m_desc;

    // Contains all shortcuts in the format of {shortcut, description}, e.g. {alt + _L("Left mouse button"), _L("Part_selection")}
    std::vector<std::pair<wxString, wxString>> m_shortcuts_brush;
    // Contains all shortcuts in the format of {shortcut, description}, e.g. {alt + _L("Left mouse button"), _L("Part_selection")}
    std::vector<std::pair<wxString, wxString>> m_shortcuts_bucket_fill;
    // Contains all shortcuts in the format of {shortcut, description}, e.g. {alt + _L("Left mouse button"), _L("Part_selection")}
    std::vector<std::pair<wxString, wxString>> m_shortcuts_gap_fill;
    // The two ways every slider in the panel takes a typed value. They hold whatever tool is selected,
    // so they are tacked onto each of the lists above and stand on their own when no tool is active.
    std::vector<std::pair<wxString, wxString>> m_shortcuts_sliders;

    // Icons for the panel's icon buttons (tools, views, mapping, tiling, layer actions). Loaded through IconManager with
    // the same colour/monochrome variants the main toolbar uses, so an inactive button shows the icon in
    // the theme's normal (grey) foreground colour and an active one shows it in its original colours -
    // matching the toolbar's selected/unselected look. Uploaded once on first panel render.
    IconManager                                m_panel_icons;
    std::map<std::string, IconManager::Icons>  m_panel_icon_map; // file name -> [normal, colour, disabled]
    bool                                       m_panel_icons_tried = false;
    void                                       ensure_panel_icons();

    // One illustration under a tooltip's text: a still image or an animation (see AnimatedTexture),
    // named by file within resources/images/texture_displacement, with a caption under it. Several of
    // them in one tooltip are laid out side by side, which is how a setting is shown as a comparison -
    // the same model at two values of it.
    struct TipMedia
    {
        std::string file;
        wxString    caption;
    };

    // Every tooltip the panel shows. Placed beside the panel rather than under the mouse: the panel is
    // pinned to the right edge of the canvas, so a tooltip left to follow the mouse covers the control
    // it is explaining, and one carrying an illustration covers most of the panel with it.
    //
    // `media` is drawn under the text, at the tooltip's full width; files that are missing or will not
    // decode are skipped, so a tooltip whose illustration has not been drawn yet is exactly the text
    // tooltip it was before.
    void panel_tooltip(const std::string &text, const std::vector<TipMedia> &media = {});
    void panel_tooltip(const wxString &text, const std::vector<TipMedia> &media = {});
    void render_tip_media(const std::vector<TipMedia> &media, float width);

    // ---- The rows the panel is built from ----
    //
    // One heading, one label-plus-slider row, one icon button, one separator, and every part of the
    // panel draws itself out of those. They are members and not lambdas inside on_render_input_window
    // because the picture card is drawn from another function: while they were local to that one, the
    // card had to grow a second set of its own, and that is why the two halves of the panel did not
    // look or behave alike - the card's rows had no label column, no range in the tooltip and no way
    // to type a value.
    //
    // The metrics are taken from the ImGui style in force rather than passed in, so a row measures the
    // same wherever it is called from.
    float panel_gap() const;            // between two items sharing a row
    float panel_label_w() const;        // the label column of a label + slider row
    float panel_edit_icon_w() const;    // the type-a-value icon beside a slider, as tall as the slider
    float panel_edit_icon_room() const; // what the slider's own width gives up for that icon

    // The tooltip for the item just drawn.
    void hover_tip(const std::string &text, const std::vector<TipMedia> &media = {});
    void hover_tip(const wxString &text, const std::vector<TipMedia> &media = {});

    // Framed icon toggle: a 1 px frame, and when on a teal frame over a teal tint with the icon in its
    // original colours (IconManager's color_wite_gray variant [1]); off, the theme's grey variant [0].
    // `unavailable`, when not empty, draws it faded but still hoverable, so the tooltip can say why it
    // cannot be used - a disabled ImGui item would swallow the hover and leave the user guessing.
    bool icon_toggle(int uid, const std::string &iconfile, bool active, float sz, const wxString &label,
                     const wxString &tip_text, const std::vector<TipMedia> &media = {},
                     const wxString &unavailable = wxString());
    // Borderless icon button (non-toggle): always the grey monochrome variant.
    bool icon_button(int uid, const std::string &iconfile, float sz, const wxString &label,
                     const wxString &tip_text, const std::vector<TipMedia> &media = {});
    // A short vertical rule between groups of buttons on one row; call it right after an item.
    void vsep(float h);
    void heading(const wxString &text);
    // A heading across the row with what it adds up to on the right, in the disabled colour. A
    // ChromaStack step's: not a control, since the steps are what open and close.
    void heading(const wxString &text, const std::string &summary, float card_pad);
    // What the panel shows while the volume has no layers: ChromaStack or Displacement, each adding
    // the first layer of its kind.
    void render_mode_picker(float panel_w, bool busy);
    int    m_mode_picker_hovered     = -1; // the card whose picture is playing, -1 for none
    double m_mode_picker_hover_start = 0.;
    // The label column of a row, clamped to one width so every field starts at the same x.
    void slider_label(const wxString &label);

    // Draws `slider` at `item_w` (SetNextItemWidth's convention: negative measures back from the right
    // edge, and the caller has already left panel_edit_icon_room() in it), then the edit icon. The
    // range goes on both tooltips; `tip` and its illustrations `media` on the slider's own. Returns
    // whatever the slider returned.
    bool typed_row(const char *id, float item_w, const wxString &tip, const std::vector<TipMedia> &media,
                   const std::string &range, const std::function<bool()> &slider);
    // The two forms every slider in the panel is one of. They derive the range from the bounds they are
    // already given, so no row states its bounds or its format twice and the tooltip cannot drift from
    // the track. `item_w` is as typed_row() takes it.
    bool typed_slider(const char *id, float item_w, float *v, float v_min, float v_max, const char *format,
                      bool log, const wxString &tip, const std::vector<TipMedia> &media = {});
    bool typed_slider_int(const char *id, float item_w, int *v, int v_min, int v_max, const char *format,
                          bool log, const wxString &tip, const std::vector<TipMedia> &media = {});
    // Label column + the slider filling the rest of the row. `right_inset` keeps a card's inner padding.
    bool float_row(const char *id, const wxString &label, float *v, float v_min, float v_max, const char *format,
                   bool log, float right_inset, const wxString &tip, const std::vector<TipMedia> &media = {});
    bool int_row(const char *id, const wxString &label, int *v, int v_min, int v_max, const char *format,
                 float right_inset, const wxString &tip, const std::vector<TipMedia> &media = {});

    // A layer's name as the panel shows it: its own, or its slot number when it has none.
    static std::string layer_name(const TextureDisplacementLayer &l);
    // Painted on any model part. The selectors flush into the model at the end of every stroke.
    bool slot_painted(int slot) const;

    // Screen rectangle a tooltip places itself beside: the panel window, or - while the texture picker
    // is up and tooltips are coming from inside it - the picker popup, which already sits beside the
    // panel. Both are set from the window's own rectangle as it is drawn.
    ImVec2 m_tooltip_anchor_min{0.f, 0.f};
    ImVec2 m_tooltip_anchor_max{0.f, 0.f};
    // Illustrations any tooltip has shown, decoded and uploaded once (see AnimatedTexture.hpp).
    AnimatedTextureCache m_tip_media;
    // Which tooltip's illustrations are on screen, and when they first appeared: an animation plays
    // from its first frame each time its tooltip opens, rather than from wherever a free-running clock
    // happened to be.
    std::string m_tip_media_key;
    double      m_tip_media_start  = 0.;
    int         m_tip_media_frame  = -2; // the frame it was last drawn on, to spot the tooltip reopening
    // How long the pointer has rested on the control a tooltip belongs to, and when one was last on
    // screen, both on the real clock tip_now() keeps (see the .cpp for why ImGui's own will not do).
    ImVec2 m_tip_item{-1.f, -1.f};
    double m_tip_hover_since = 0.;
    double m_tip_last_shown  = -1e9;
    // The frame a tooltip was last drawn on, and how many it has been drawn on in a row: ImGui hides
    // one on its first frame while it measures it, so it has to be kept on screen to be seen at all.
    int m_tip_shown_frame = -2;
    int m_tip_settled     = 0;
};

} // namespace Slic3r::GUI

#endif // slic3r_GLGizmoTextureDisplacement_hpp_
