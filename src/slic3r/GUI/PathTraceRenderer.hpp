#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <initializer_list>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "libslic3r/Color.hpp"
#include "libslic3r/PathTracer.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libvgcode/include/PathVertex.hpp"
#include "libvgcode/include/Types.hpp"

namespace Slic3r {

class GLShaderProgram;
class GLVolume;

namespace GUI {

class GLCanvas3D;
class ImGuiWrapper;
class PartPlate;
class PartPlateList;
class Size;
enum class NotificationType;
struct Camera;

struct PreviewFilamentColor
{
    std::array<uint8_t, 3> clamped_rgb{};
    Vec3f linear_rgb{0.75f, 0.77f, 0.80f};
};

// Draws a canvas by GPU path tracing, see docs/HLSD/path-tracer.md. Everything of the path tracer lives
// here, and a friend of GLCanvas3D, it reads the volumes, toolpaths and view state of its canvas.
class PathTraceRenderer
{
public:
    explicit PathTraceRenderer(GLCanvas3D& canvas);
    ~PathTraceRenderer();

    // OpenGL 4.3 with the shaders of the path tracer built, or being built. Makes no OpenGL call.
    static bool is_available();
    // Whether the path tracer draws this volume, or the rasterizer draws it over the path traced image.
    static bool draws_volume(const GLVolume& volume);
    // Checks the build of the path tracer's shaders while this canvas waits for them, with its OpenGL context
    // current: until they are built, the rasterizer draws the canvas and a notification says why.
    void poll_shaders();
    bool is_waiting_for_shaders() const { return m_waiting_for_shaders; }
    // Path tracing is the shading model of this canvas and can run, its shaders built. The scene stays for as
    // long as this is true.
    bool is_selected() const;
    // Whether to path trace now: selected, and no open view that draws the objects through its own shaders.
    bool is_enabled() const;

    enum class StepResult {
        NeedFullRender,
        AccumulatedNoResolve,
        DeferredGpuBusy,
        ResolvedNeedPresent
    };

    // Draws the scene over the rasterized bed, false if the rasterizer has to draw it instead.
    // draw_under draws what the path traced scene covers, with the depth test on, after the bed is lit.
    bool render(const Camera& source_camera, const Size& canvas_size, const std::function<void()>& draw_under = {});
    // Lightweight progressive step driven from idle without compositing or SwapBuffers on non-resolved steps.
    bool can_step_without_present() const;
    StepResult step_progressive(const Camera& source_camera, const Size& canvas_size);
    // True when a progressive step just resolved and is waiting for a full present frame.
    bool has_pending_resolve_present() const { return m_just_resolved_in_step; }
    size_t transform_signature() const { return m_transform_signature; }
    // Cached Preview layer Z array for shell compositing when the top layer slider is lowered.
    const std::vector<double>& preview_layer_zs();
    // Whether the image on screen is final, so that the scene cache may keep it.
    bool is_frame_final() const;
    void render_fps_overlay(ImGuiWrapper& imgui) const;
    void stop_worker();
    void release_gl_resources();
    // Frees the scene, so that it is built anew when next path traced. Without a current OpenGL context
    // its GL objects stay until this canvas next renders, which frees or overwrites them.
    void release_scene(bool gl_current = true);

private:
    struct QualitySettings {
        uint32_t cfg_max_samples;
        int cfg_bounces;
        int max_trans_bounces;
        int shadow_max_hits;
        int quality_preset;
        // GPU time per frame of the progressive passes, and the range of the interactive resolution.
        float tile_budget_ms;
        float min_orbit_scale;
        float max_orbit_scale;
        // Adaptive sampling: the error of a pixel's average, in steps of 8 bit sRGB, below which it stops
        // taking samples, see adaptive_error in pathtrace.comp.
        float adaptive_error;
        // Stratified FILAMENT_LAYERS albedo cache: number of power-of-2 Owen-Sobol samples that run
        // the full Kubelka-Munk layer walk before reusing the accumulated mixed albedo.
        int layer_cache_samples;
        // The share of the full render size the progressive passes take on each side, or 0 to choose it
        // from the measured cost, see choose_progressive_scale().
        float resolution_scale;
        // The GPU time a sample at the full render size may take before the automatic scale lowers the
        // resolution: higher presets wait longer for a sharp image.
        float auto_sample_ms;
    };

    GLCanvas3D& m_canvas;

    size_t m_requested_signature{0};
    PathTraceGpuScene m_gpu_scene;
    // Number of primitives currently uploaded in TriangleBuffer (m_gpu_scene.triangles is freed after upload).
    size_t m_gpu_prim_count{0};
    // Whether the uploaded scene has shading normals, which do not stay on the CPU.
    bool m_gpu_has_vertex_normals{false};
    std::vector<uint32_t> m_gpu_tri_vertex_id;
    // Compact material palette (16 B/unique material), per-material opacities, and per-primitive 32-bit material IDs.
    std::vector<std::array<float, 4>> m_gpu_materials;
    std::vector<float> m_gpu_material_alphas;
    std::vector<uint32_t> m_gpu_material_indices;
    // Per-palette extruder ID (SIZE_MAX for fixed materials) and cached opacity in Prepare, enabling O(palette) color updates.
    std::vector<size_t> m_prepare_material_ext_id;
    std::vector<float> m_prepare_material_alpha;
    // Preview O(palette) color-update metadata for Summary/Tool views without per-layer custom overrides.
    libvgcode::EViewType m_preview_palette_view_type{libvgcode::EViewType::COUNT};
    bool m_preview_palette_by_extruder{false};
    std::vector<uint32_t> m_preview_palette_rep_vid;
    bool m_scene_has_translucent{false};
    size_t m_preview_color_signature{0};
    std::chrono::steady_clock::time_point m_last_change_time{};
    unsigned int m_gpu_node_buffer{0};
    unsigned int m_gpu_triangle_buffer{0};
    unsigned int m_gpu_shading_buffer{0};
    unsigned int m_gpu_material_buffer{0};
    unsigned int m_gpu_km_buffer{0};
    unsigned int m_gpu_opacity_palette_buffer{0};
    // Shading normals of the triangles, Prepare only: toolpaths have their own bead normals.
    unsigned int m_gpu_normal_buffer{0};
    unsigned int m_gpu_instance_buffer{0};
    unsigned int m_gpu_tlas_buffer{0};
    unsigned int m_gpu_display_image{0};
    bool m_layer_cache_filtered{false};
    // Path tracing is the shading model of this canvas, which waits for the path tracer's shaders to be
    // built, see poll_shaders().
    bool m_waiting_for_shaders{false};

    // Path tracing is the shading model of this canvas and the graphics card can run it.
    bool is_chosen() const;
    unsigned int m_gpu_trans_display_image{0};
    // Key of the OpenGL context whose shared accumulation, denoiser, interactive and history images this
    // renderer draws with; registered when first needed.
    const void* m_shared_pool_key{nullptr};
    // Sub-rect of the shared interactive display images holding this canvas's last orbit frame, when it
    // owns the shared pool.
    std::array<unsigned int, 2> m_gpu_interactive_size{0, 0};
    // The progressive passes render into the top left corner too, at this share of the full render size
    // on each side, and the full resolution display image last resolved holds this size.
    float m_progressive_scale{1.0f};
    std::array<unsigned int, 2> m_gpu_display_size{0, 0};
    // Whether the automatic scale of this accumulation is chosen, from the GPU time of its first tiles.
    bool m_progressive_scale_chosen{false};
    struct History {
        bool valid{false};
        int read_set{1}; // 0: primary accumulation/aux images, 1: pool->history_images
        size_t scene_signature{0};
        std::array<unsigned int, 2> size{0, 0};
        PathTraceCamera camera;
        uint32_t frame{0};
    };
    History m_history;
    std::array<unsigned int, 2> m_gpu_image_size{0, 0};
    size_t m_gpu_scene_signature{0};
    size_t m_geom_signature{0};
    size_t m_transform_signature{0};
    struct VolumeBlas {
        uint32_t root_node{0};
        uint32_t node_count{0};
        uint32_t tri_offset{0};
        uint32_t tri_count{0};
        Vec3f local_bounds_min{Vec3f::Zero()};
        Vec3f local_bounds_max{Vec3f::Zero()};
        // The part this BLAS holds, for all the instances of its object, see pathtrace_part_key(). Object
        // indices go stale when an arrange or an undo reorders the objects of the model, which keeps
        // the meshes and so this BLAS. Zero for the toolpaths and the plates.
        std::pair<size_t, size_t> part_key{0, 0};
        int plate_idx{-1};
        // The leaves hold toolpath beads instead of triangles.
        bool beads{false};
    };
    std::vector<VolumeBlas> m_volume_blas;
    std::vector<PathTraceGpuInstance> m_gpu_instances;
    bool m_any_instance_partly_inside{false};
    bool m_any_instance_slice_error{false};
    uint32_t m_gpu_samples{0};
    uint32_t m_last_resolved_samples{0};
    uint32_t m_max_samples{2048};
    bool m_is_interactive{false};
    static constexpr int GPU_TIMER_SLOTS = 4;
    // Begin and end timestamps of the path tracing dispatches, ring-buffered across GPU_TIMER_SLOTS
    // frames so completed queries are read without stalling earlier frames in the pipeline.
    std::array<unsigned int, 2 * GPU_TIMER_SLOTS> m_gpu_timer_queries{};
    int m_gpu_timer_query_idx{0};
    std::array<bool, GPU_TIMER_SLOTS> m_gpu_timer_query_in_flight{};
    std::array<bool, GPU_TIMER_SLOTS> m_gpu_timer_is_interactive{};
    std::array<std::array<unsigned int, 2>, GPU_TIMER_SLOTS> m_gpu_timer_res{};
    // Tiles dispatched in each timer slot, whether that dispatch was a short end-of-sample tail,
    // and its timing epoch (bumped on FILAMENT_LAYERS Phase 1 -> Phase 2 to discard stale timings).
    std::array<uint32_t, GPU_TIMER_SLOTS> m_gpu_timer_tiles{};
    std::array<bool, GPU_TIMER_SLOTS> m_gpu_timer_short_tail{};
    std::array<uint32_t, GPU_TIMER_SLOTS> m_gpu_timer_slot_epoch{};
    uint32_t m_gpu_timer_epoch{0};
    float m_gpu_ms_per_tile{0.0f};
    // 3-sample median filter for progressive ms/tile: uses max on 2 samples so slowdowns are not
    // masked, and supports immediate bypass on severe (>1.35x budget) overruns.
    class TileTimeFilter
    {
    public:
        float add(float ms, bool bypass_median = false)
        {
            if (bypass_median) {
                m_values.fill(ms);
                m_count = 1;
                m_next = 1;
                return ms;
            }
            m_values[m_next] = ms;
            m_next = (m_next + 1) % m_values.size();
            m_count = std::min(m_count + 1, m_values.size());
            if (m_count == 1)
                return m_values[0];
            if (m_count == 2)
                return std::max(m_values[0], m_values[1]);
            float a = m_values[0];
            float b = m_values[1];
            float c = m_values[2];
            if (a > b) std::swap(a, b);
            if (b > c) std::swap(b, c);
            if (a > b) std::swap(a, b);
            return b;
        }
        void clear() { m_count = m_next = 0; }

    private:
        std::array<float, 3> m_values{};
        size_t m_count{0};
        size_t m_next{0};
    };
    TileTimeFilter m_gpu_ms_per_tile_filter;
    // The mean of the last GPU times of the dispatches, for the overlay only: a single one follows the
    // tiles of its frame and changes too fast to read.
    class TimeMean
    {
    public:
        void add(float ms)
        {
            m_values[m_next] = ms;
            m_next = (m_next + 1) % m_values.size();
            m_count = std::min(m_count + 1, m_values.size());
        }
        void clear() { m_count = m_next = 0; }
        bool empty() const { return m_count == 0; }
        float value() const { return empty() ? 0.0f : std::accumulate(m_values.begin(), m_values.begin() + m_count, 0.0f) / float(m_count); }

    private:
        std::array<float, 10> m_values{};
        size_t m_count{0};
        size_t m_next{0};
    };
    float m_gpu_dispatch_time_ms{0.0f};
    TimeMean m_gpu_dispatch_full_res_ms;
    TimeMean m_gpu_dispatch_interactive_ms;
    uint32_t m_tile_cursor{ 0 };
    uint32_t m_tiles_per_frame{ 6 };
    uint32_t m_prev_tiles_per_frame{ 0 };
    // Starts at the lowest scale of the presets: nothing has been timed yet for the first dispatch, which
    // could otherwise stall a weak GPU.
    float    m_dynamic_orbit_scale{ 0.15f };
    struct CachedPartBlas {
        std::vector<PathTraceGpuNode> nodes;
        std::vector<PathTraceGpuTriangle> triangles;
        std::vector<PathTraceGpuNormals> normals;
        std::weak_ptr<const TriangleMesh> mesh_guard;
        size_t bytes{0};
        uint64_t lru_tick{0};
    };
    struct PartBlasCacheKey {
        const TriangleMesh* mesh{nullptr};
        size_t vertex_count{0};
        size_t index_count{0};
        const void* vertices_data{nullptr};
        bool smooth_normals{true};
        bool operator<(const PartBlasCacheKey& other) const {
            return std::tie(mesh, vertex_count, index_count, vertices_data, smooth_normals) <
                   std::tie(other.mesh, other.vertex_count, other.index_count, other.vertices_data, other.smooth_normals);
        }
    };
    static constexpr size_t PART_BLAS_CACHE_MAX_BYTES = 256u * 1024u * 1024u;
    std::map<PartBlasCacheKey, std::shared_ptr<CachedPartBlas>> m_part_blas_cache;
    size_t m_part_blas_cache_bytes{0};
    uint64_t m_part_blas_lru_counter{0};
    void prune_part_blas_cache();

    struct SceneBuildResult {
        size_t geom_signature{0};
        size_t color_signature{0};
        PathTraceGpuScene gpu_scene;
        std::vector<std::array<float, 4>> gpu_materials;
        std::vector<float> gpu_material_alphas;
        std::vector<uint32_t> gpu_material_indices;
        std::vector<size_t> prepare_material_ext_id;
        std::vector<float> prepare_material_alpha;
        libvgcode::EViewType preview_palette_view_type{libvgcode::EViewType::COUNT};
        bool preview_palette_by_extruder{false};
        std::vector<uint32_t> preview_palette_rep_vid;
        bool has_translucent{false};
        std::vector<VolumeBlas> volume_blas;
        std::vector<uint32_t> gpu_tri_vertex_id;
        std::vector<std::pair<PartBlasCacheKey, std::shared_ptr<CachedPartBlas>>> new_cached_blas;
        size_t cached_parts_reused{0};
    };
    struct BvhJob {
        size_t geom_signature{0};
        // The colors the triangles are extracted with.
        size_t color_signature{0};
        bool is_preview{false};
        bool smooth_normals{true};
        // Subsurface scattering family of each extruder's filament, read from the presets on the GUI thread.
        std::vector<int> extruder_sss_families;
        // Raw snapshots captured cheaply on the GUI thread and expanded asynchronously on the worker thread.
        struct RawPreviewData {
            libvgcode::EViewType view_type{libvgcode::EViewType::COUNT};
            bool merge_by_color{false};
            bool any_marker{false};
            bool travels_visible{false};
            bool wipes_visible{false};
            std::array<bool, libvgcode::OPTION_TYPES_COUNT> marker_visible{};
            std::array<Vec4f, libvgcode::OPTION_TYPES_COUNT> marker_albedo{};
            std::array<float, libvgcode::OPTION_TYPES_COUNT> marker_scale{};
            std::array<bool, libvgcode::GCODE_EXTRUSION_ROLES_COUNT> role_visible{};
            std::shared_ptr<const std::vector<libvgcode::PathVertex>> vertices;
            std::shared_ptr<const std::vector<libvgcode::ColorWithAlpha>> colors;
            std::vector<PreviewFilamentColor> filament_colors;
        };
        RawPreviewData raw_preview;
        struct RawMeshChunk {
            indexed_triangle_set its;
            std::shared_ptr<const TriangleMesh> shared_mesh;
            Vec4f albedo{0.72f, 0.72f, 0.72f, 1.0f};
            uint32_t extruder_id{1};
        };
        struct RawVolumeGroup {
            std::pair<size_t, size_t> part_key{0, 0};
            std::vector<RawMeshChunk> chunks;
            std::shared_ptr<const CachedPartBlas> cached_blas;
            PartBlasCacheKey cache_key;
            bool cache_eligible{false};
        };
        std::vector<RawVolumeGroup> raw_volume_groups;
        struct PlateTriangles {
            int plate_idx{-1};
            std::vector<PathTraceTriangle> triangles;
        };
        std::vector<PlateTriangles> plate_groups;
    };
    static SceneBuildResult build_scene_async(BvhJob job, std::shared_ptr<std::atomic<bool>> cancel_token);
    std::future<SceneBuildResult> m_bvh_future;
    std::shared_ptr<std::atomic<bool>> m_bvh_cancel_token;
    size_t m_bvh_job_signature{0};
    bool m_just_resolved_in_step{false};
    std::vector<int> m_cached_sss_families;
    bool m_sss_families_cached{false};
    size_t m_cached_preview_layers_sig{0};
    std::vector<double> m_cached_preview_layer_zs;
    bool m_cached_preview_layers_sorted{false};

    bool render_impl(const Camera& source_camera, const Size& canvas_size, const std::function<void()>& draw_under, bool step_only, StepResult& out_step);

    // Marks everything on the GPU as never uploaded.
    void forget_uploads();
    void free_cpu_scene();
    void reset_accumulation();
    bool has_gpu_resources() const;
    // Frees scene buffers, display images, timer queries and working-pool ownership without tearing down
    // context-shared lazy compute shaders (preserved across re-slices and scene clears).
    void release_scene_gl_resources();
    void release_scene_only(bool gl_current);
    bool evict_other_scenes();
    bool give_up_on_scene(size_t geom_signature, const char* reason);
    QualitySettings quality_settings() const;
    void extract_preview_toolpaths(BvhJob& job, const std::vector<ColorRGBA>& extruder_colors, bool plate_visible, PartPlate* current_plate) const;
    void extract_prepare_volumes(BvhJob& job, const std::vector<ColorRGBA>& extruder_colors, bool plate_visible, PartPlateList& plate_list);
    void update_scene_colors(const std::vector<ColorRGBA>& extruder_colors, const std::vector<int>& sss_families, size_t preview_color_signature);
    bool upload_scene(size_t geom_signature);
    bool allocate_display_images(uint32_t full_width, uint32_t full_height, size_t geom_signature);
    bool acquire_shared_images(uint32_t full_width, uint32_t full_height,
                               uint32_t max_interactive_width, uint32_t max_interactive_height,
                               size_t geom_signature, bool need_layer_cache);
    void update_instances_and_tlas(size_t transform_signature);
    void read_back_gpu_times(int write_query_idx, uint32_t full_width, float min_orbit_scale, float max_orbit_scale, float tile_budget_ms);
    int count_in_flight_gpu_timers() const;
    // Patches TriangleBuffer opacities in-place on GPU from per-material palette opacities.
    void patch_triangle_opacities_gpu(const std::vector<float>& palette_opacities);
    GLShaderProgram* opacity_patch_shader(bool wait_ready = false);
    // Picks the automatic scale of the progressive passes once the GPU time of their tiles is known, and
    // returns whether it changed.
    bool choose_progressive_scale(uint32_t full_width, uint32_t full_height, float target_sample_ms);
    // Resolves the accumulation of the last pass into the interactive or the full resolution display
    // images, through the denoiser.
    void resolve_image(GLShaderProgram& shader, const Camera& source_camera, bool interactive, uint32_t width, uint32_t height, uint32_t samples, int input_set = 0);
    // The path tracing program that walks the layers of opaque filaments, built when first needed;
    // nullptr if it failed to build.
    GLShaderProgram* filament_layers_shader();
    // Compile-time opaque-only shader specialization (without translucent path/shadow branches),
    // built asynchronously when needed while the eager shader renders without stalling.
    GLShaderProgram* opaque_shader(bool is_preview, bool filament_layers);
    // Lean Preview shader that reads the accumulated FILAMENT_LAYERS albedo cache without
    // compiling the Kubelka-Munk walk loop into the kernel (avoids its register pressure in Phase 2).
    GLShaderProgram* layer_cache_read_shader(bool opaque_only);
    GLShaderProgram* layer_cache_filter_shader();
    // Lightweight quarter-res Preview shader that walks only Kubelka-Munk layers for 1 pixel of
    // each 2x2 block per interactive frame, avoiding megakernel register pressure and warp stalls.
    GLShaderProgram* interactive_layer_walk_shader(bool opaque_only = false);
    // Interactive Pass-B specialization (PT_LAYER_CACHE_READ + PT_INTERACTIVE_LAYER_REPROJ),
    // keeping progressive Phase-2 PT_LAYER_CACHE_READ free of reprojection register overhead.
    GLShaderProgram* interactive_layer_read_shader(bool opaque_only);
    void filter_layer_albedo_cache(uint32_t width, uint32_t height);
    // Composites the path traced display images over the rasterized bed and what draw_under draws.
    void render_composite(const Size& canvas_size, const std::function<void()>& draw_under);
};

} // namespace GUI
} // namespace Slic3r
