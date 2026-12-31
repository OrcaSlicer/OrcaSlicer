#ifndef slic3r_3DBed_hpp_
#define slic3r_3DBed_hpp_

#include "GLTexture.hpp"
#include "3DScene.hpp"
#include "GLModel.hpp"

#include "libslic3r/BuildVolume.hpp"
#include "libslic3r/ExPolygon.hpp"

#include "libslic3r/Color.hpp"
#include "libslic3r/Point.hpp"
#include <string>
#include "libslic3r/BoundingBox.hpp"
#include <tuple>
#include <array>
#include <optional>
#include <vector>

namespace Slic3r {

class GLShaderProgram;

namespace GUI {

class GLCanvas3D;

/*
class GeometryBuffer
{
    struct Vertex
    {
        Vec3f position{ Vec3f::Zero() };
        Vec2f tex_coords{ Vec2f::Zero() };
    };

    std::vector<Vertex> m_vertices;

public:
    bool set_from_triangles(const std::vector<Vec2f> &triangles, float z);
    bool set_from_lines(const Lines& lines, float z);
    //BBS: add APi to set from 3d lines
    bool set_from_3d_Lines(const Lines3& lines);

    const float* get_vertices_data() const;
    unsigned int get_vertices_data_size() const { return (unsigned int)m_vertices.size() * get_vertex_data_size(); }
    unsigned int get_vertex_data_size() const { return (unsigned int)(5 * sizeof(float)); }
    size_t get_position_offset() const { return 0; }
    size_t get_tex_coords_offset() const { return (size_t)(3 * sizeof(float)); }
    unsigned int get_vertices_count() const { return (unsigned int)m_vertices.size(); }
};
*/

bool init_model_from_poly(GLModel &model, const ExPolygon &poly, float z);

class Bed3D
{
public:
    // ORCA make bed colors accessable for 2D bed
    static ColorRGBA DEFAULT_MODEL_COLOR;
    static ColorRGBA DEFAULT_MODEL_COLOR_DARK;
    static ColorRGBA DEFAULT_SOLID_GRID_COLOR;
    static ColorRGBA DEFAULT_TRANSPARENT_GRID_COLOR;

    static void update_render_colors();
    static void load_render_colors();

    class Axes
    {
    public:
        static const float DefaultStemRadius;
        static const float DefaultStemLength;
        static const float DefaultTipRadius;
        static const float DefaultTipLength;

    private:
        Vec3d m_origin{ Vec3d::Zero() };
        float m_stem_length{ DefaultStemLength };
        GLModel m_arrow;

    public:
        const Vec3d& get_origin() const { return m_origin; }
        void set_origin(const Vec3d& origin) { m_origin = origin; }
        void set_stem_length(float length) {
            m_stem_length = length;
            m_arrow.reset();
        }
        float get_total_length() const { return m_stem_length; } // + DefaultTipLength; } // ORCA axis without arrow
        void render();
    };

public:
    enum class Type : unsigned char
    {
        // The print bed model and texture are available from some printer preset.
        System,
        // The print bed model is unknown, thus it is rendered procedurally.
        Custom
    };

private:
    BuildVolume m_build_volume;
    Type m_type{ Type::System };
    //std::string m_texture_filename;
    std::string m_model_filename;
    // Print volume bounding box exteded with axes and model.
    BoundingBoxf3 m_extended_bounding_box;
    BoundingBoxf3 m_printable_bounding_box;
    // Slightly expanded print bed polygon, for collision detection.
    //Polygon m_polygon;
    GLModel m_triangles;
    //GLModel m_gridlines;
    // GLTexture m_texture;
    // temporary texture shown until the main texture has still no levels compressed
    //GLTexture m_temp_texture;
    GLModel m_model;
    // ORCA: realistic view. The bed of a printer without a model of it, its printable area, with normals for the
    // build sheet shader.
    GLModel m_surface;
    // ORCA: realistic view. Whether the bed is drawn as a textured build sheet, and the eye space light of static
    // shadows, if any, as the last render() was given them.
    bool                 m_textured{ false };
    std::optional<Vec3d> m_static_light_dir;
    // ORCA: realistic view. m_model in two, the faces the build sheet covers and the rest of the bed, drawn in its
    // place when the bed is textured, and the file they were split from: none until the bed is first drawn textured.
    GLModel     m_model_sheet;
    GLModel     m_model_rest;
    std::string m_model_split_filename;
    Vec3d m_model_offset{ Vec3d::Zero() };
    GLModel m_gravity_arrow;
    float   m_gravity_arrow_length{ 0.f };
    Axes m_axes;

    float m_scale_factor{ 1.0f };
    //BBS: add part plate related logic
    Vec2d m_position{ Vec2d::Zero() };
    std::vector<Vec2d>  m_bed_shape;
    std::vector<std::vector<Vec2d>> m_extruder_shapes;
    std::vector<double> m_extruder_heights;
    bool m_is_dark = false;

public:
    Bed3D() = default;
    ~Bed3D() = default;

    // Update print bed model from configuration.
    // Return true if the bed shape changed, so the calee will update the UI.
    //FIXME if the build volume max print height is updated, this function still returns zero
    // as this class does not use it, thus there is no need to update the UI.
    // BBS
    bool set_shape(const Pointfs& printable_area, const double printable_height, std::vector<Pointfs> extruder_areas, std::vector<double> extruder_heights, const std::string& custom_model, bool force_as_custom = false,
        const Vec2d position = Vec2d::Zero(), bool with_reset = true);

    void set_position(Vec2d& position);
    void set_axes_mode(bool origin);
    void set_axes_origin(const Vec3d& origin) { m_axes.set_origin(origin); }   // Design tab: triad at bed centre
    const Vec2d& get_position() const { return m_position; }

    // Build volume geometry for various collision detection tasks.
    const BuildVolume& build_volume() const { return m_build_volume; }
    BuildVolume& build_volume() { return m_build_volume; }

    // Was the model provided, or was it generated procedurally?
    Type get_type() const { return m_type; }
    // Was the model generated procedurally?
    bool is_custom() const { return m_type == Type::Custom; }

    // get the bed shape type
    BuildVolume_Type get_build_volume_type() const { return m_build_volume.type(); }

    // Bounding box around the print bed, axes and model, for rendering.
    const BoundingBoxf3& extended_bounding_box() const { return m_extended_bounding_box; }
    const BoundingBoxf3 &printable_bounding_box() const { return m_printable_bounding_box; }

    // Check against an expanded 2d bounding box.
    //FIXME shall one check against the real build volume?
    bool contains(const Point& point) const;
    Point point_projection(const Point& point) const;

    // textured: draws the bed as a textured build sheet, lit as the objects are, from static_light_dir (eye space)
    // when static shadows give one.
    void render(GLCanvas3D& canvas, const Transform3d& view_matrix, const Transform3d& projection_matrix, bool bottom, float scale_factor, bool show_axes,
        bool textured, const std::optional<Vec3d>& static_light_dir);

    void on_change_color_mode(bool is_dark);

private:
    //BBS: add partplate related logic
    // Calculate an extended bounding box from axes and current model for visualization purposes.
    BoundingBoxf3 calc_printable_bounding_box() const;
    BoundingBoxf3 calc_extended_bounding_box() const;
    void update_model_offset();
    //BBS: with offset
    void update_bed_triangles();
    static std::tuple<Type, std::string, std::string> detect_type(const Pointfs& shape);
    void render_internal(GLCanvas3D& canvas, const Transform3d& view_matrix, const Transform3d& projection_matrix, bool bottom, float scale_factor,
        bool show_axes);
    void render_axes();
    void render_system(GLCanvas3D& canvas, const Transform3d& view_matrix, const Transform3d& projection_matrix, bool bottom);
    //void render_texture(bool bottom, GLCanvas3D& canvas);
    // Splits the bed model into m_model_sheet and m_model_rest.
    void split_model();
    void render_model(const Transform3d& view_matrix, const Transform3d& projection_matrix);
    void render_custom(GLCanvas3D& canvas, const Transform3d& view_matrix, const Transform3d& projection_matrix, bool bottom);
    void render_default(bool bottom, const Transform3d& view_matrix, const Transform3d& projection_matrix);
    // Draws m_surface as a textured build sheet; false when it cannot.
    bool render_surface(const Transform3d& view_matrix, const Transform3d& projection_matrix);
    // The uniforms of printbed_surface, apart from the matrices, grain and those of set_print_volume_uniforms().
    void set_surface_uniforms(GLShaderProgram& shader, const Transform3d& view_matrix) const;
    // The area every nozzle reaches on a printer with several, which hotbed and printbed_surface draw the rest of lighter.
    void set_print_volume_uniforms(GLShaderProgram& shader) const;
    void render_gravity_arrow(const Transform3d& view_matrix, const Transform3d& projection_matrix);

    // BBS: remove the bed picking logic
    // void register_raycasters_for_picking(const GLModel::Geometry& geometry, const Transform3d& trafo);
};

} // GUI
} // Slic3r

#endif // slic3r_3DBed_hpp_
