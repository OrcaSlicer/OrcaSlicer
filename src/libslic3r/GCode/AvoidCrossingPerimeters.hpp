#ifndef slic3r_AvoidCrossingPerimeters_hpp_
#define slic3r_AvoidCrossingPerimeters_hpp_

#include "../ExPolygon.hpp"
#include "../EdgeGrid.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/BoundingBox.hpp"
#include <memory>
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

    // What planning the travels of a layer needs and no travel changes.
    struct LayerData {
        const Layer             *layer { nullptr };
        // Lslices offseted by half an external perimeter width. Used for detection if line or polyline is inside of any
        // polygon.
        ExPolygons               lslices_offset;
        std::vector<BoundingBox> lslices_offset_bboxes;
        // Used for detection of line or polyline is inside of any polygon.
        EdgeGrid::Grid           grid_lslice;
        // For travels inside the object, and the extents of its polygons.
        Boundary                 internal;
        BoundingBox              internal_extents;
    };
    // Shared and never copied: the grids point into the polygons next to them.
    using LayerDataPtr  = std::shared_ptr<const LayerData>;
    using LayerDataPtrs = std::vector<LayerDataPtr>;

    // Reads the layer, the object layer below a support layer, the config and the filaments of the model's parts. The
    // export changes none of them, so it prepares its layers ahead, several at a time.
    static LayerDataPtr prepare_layer(const Layer &layer);
    // Takes the layers prepared for the print z about to be generated, replacing the previous ones. A layer that is not
    // among them is prepared on the spot.
    void        set_prepared_layers(LayerDataPtrs &&layers) { m_prepared_layers = std::move(layers); }

private:
    LayerDataPtr                    layer_data(const Layer &layer) const;
    std::shared_ptr<const Boundary> internal_boundary(const Layer &layer, const Point &start, const Point &end) const;

    bool           m_use_external_mp { false };
    // just for the next travel move
    bool           m_use_external_mp_once { false };
    // this flag disables reduce_crossing_wall just for the next travel move
    // we enable it by default for the first travel move in print
    bool           m_disabled_once { true };

    LayerDataPtrs                   m_prepared_layers;
    // The layer passed to init_layer().
    LayerDataPtr                    m_layer_data { std::make_shared<const LayerData>() };
    // All needed data for travels inside object, null until a travel needs it.
    std::shared_ptr<const Boundary> m_internal;
    // Store all needed data for travels outside object
    Boundary m_external;
};

} // namespace Slic3r

#endif // slic3r_AvoidCrossingPerimeters_hpp_
