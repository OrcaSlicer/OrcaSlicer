#ifndef slic3r_AvoidCrossingPerimeters_hpp_
#define slic3r_AvoidCrossingPerimeters_hpp_

#include "../ExPolygon.hpp"
#include "../EdgeGrid.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/BoundingBox.hpp"
#include <memory>
#include <optional>
#include <utility>
#include <vector>
#include "libslic3r/MultiMaterialSegmentation.hpp"

namespace Slic3r {

// Forward declarations.
class GCode;
class Layer;
class Point;

class AvoidCrossingPerimeters
{
public:
    // Routing around the objects vs. inside a single object.
    void        use_external_mp(bool use = true) { m_use_external_mp = use; };
    bool        used_external_mp() { return m_use_external_mp; }
    void        use_external_mp_once()  { m_use_external_mp_once = true; }
    bool        used_external_mp_once() { return m_use_external_mp_once; }
    void        disable_once()          { m_disabled_once = true; }
    bool        disabled_once() const   { return m_disabled_once; }
    void        reset_once_modifiers()  { m_use_external_mp_once = false; m_disabled_once = false; }

    // The areas that travels on a layer are planned with, worked out from finished layers only.
    struct LayerAreas {
        LayerAreas() = default;
        // grid_lslice points into lslices_offset.
        LayerAreas(const LayerAreas &) = delete;
        LayerAreas &operator=(const LayerAreas &) = delete;

        const Layer             *layer { nullptr };
        // Lslices shrunk by about half an external perimeter width, to tell whether a travel stays inside.
        ExPolygons               lslices_offset;
        std::vector<BoundingBox> lslices_offset_bboxes;
        EdgeGrid::Grid           grid_lslice;
        // Boundaries for travels inside and outside the object, or no value if they were not prepared.
        std::optional<Polygons>  internal;
        std::optional<Polygons>  external;
    };
    using LayerAreasPtr = std::shared_ptr<const LayerAreas>;

    static LayerAreasPtr prepare_layer(const Layer &layer, bool internal, bool external);
    // Replaces the prepared areas with those of the layers printed next.
    void        set_prepared_layers(std::vector<LayerAreasPtr> &&layers) { m_prepared_layers = std::move(layers); }

    void        init_layer(const Layer &layer);

    Polyline    travel_to(const GCode& gcodegen, const Point& point)
    {
        bool could_be_wipe_disabled;
        return this->travel_to(gcodegen, point, &could_be_wipe_disabled);
    }

    Polyline    travel_to(const GCode& gcodegen, const Point& point, bool* could_be_wipe_disabled);

    struct Boundary {
        // Collection of boundaries used for detection of crossing perimeters for travels
        Polygons                        boundaries;
        // Bounding box of boundaries
        BoundingBoxf                    bbox;
        // Precomputed distances of all points in boundaries
        std::vector<std::vector<float>> boundaries_params;
        // Used for detection of intersection between line and any polygon from boundaries
        EdgeGrid::Grid                  grid;

        void clear()
        {
            boundaries.clear();
            boundaries_params.clear();
        }
    };

private:
    bool           m_use_external_mp { false };
    // just for the next travel move
    bool           m_use_external_mp_once { false };
    // this flag disables reduce_crossing_wall just for the next travel move
    // we enable it by default for the first travel move in print
    bool           m_disabled_once { true };

    // The prepared areas of `layer`, or null.
    LayerAreasPtr  prepared_areas(const Layer &layer) const;
    // A copy of the prepared boundary, or a new one if it was not prepared.
    Polygons       boundary_for(const Layer &layer, bool external) const;

    std::vector<LayerAreasPtr> m_prepared_layers;
    // The areas of the layer that init_layer() was called with last.
    LayerAreasPtr              m_areas { std::make_shared<const LayerAreas>() };
    // Store all needed data for travels inside object
    Boundary m_internal;
    // Store all needed data for travels outside object
    Boundary m_external;
};

} // namespace Slic3r

#endif // slic3r_AvoidCrossingPerimeters_hpp_
