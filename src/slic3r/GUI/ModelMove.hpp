#ifndef slic3r_GUI_ModelMove_hpp_
#define slic3r_GUI_ModelMove_hpp_

#include "libslic3r/Model.hpp"

#include <functional>
#include <libslic3r/Geometry.hpp>
#include <libslic3r/Config.hpp>
#include <set>
#include <utility>

namespace Slic3r::GUI {

// Collect print-model changes before applying bed corrections and notifying the plates.
class ModelMove
{
public:
    explicit ModelMove(Model& model) : m_model(model) {}

    void set_instance_transform(int object_idx, int instance_idx, const Geometry::Transformation& transform)
    {
        ModelObject& object = *m_model.objects[object_idx];
        ModelInstance& instance = *object.instances[instance_idx];
        // Imported instances can retain a near-zero Z residual. Leave unchanged poses alone.
        if (instance.get_transformation().get_matrix().matrix() == transform.get_matrix().matrix())
            return;

        instance.set_transformation(transform);
        object.invalidate_bounding_box();
        m_moved_instances.emplace(object_idx, instance_idx);
    }

    bool set_volume_transform(int object_idx, int volume_idx, const Geometry::Transformation& transform)
    {
        ModelObject& object = *m_model.objects[object_idx];
        ModelVolume& volume = *object.volumes[volume_idx];
        if (volume.get_transformation() == transform)
            return false;

        volume.set_transformation(transform);
        object.invalidate_bounding_box();
        // The edited part is shared by every instance of this object.
        for (int instance_idx = 0; instance_idx < static_cast<int>(object.instances.size()); ++instance_idx)
            m_moved_instances.emplace(object_idx, instance_idx);
        return true;
    }

    // The caller receives the bed correction to mirror on the canvas, then updates plate membership.
    bool commit(PrinterTechnology technology, const std::function<void(int, int, double)>& on_update)
    {
        for (const auto& [object_idx, instance_idx] : m_moved_instances) {
            ModelObject& object = *m_model.objects[object_idx];
            const double min_z = object.get_instance_min_z(instance_idx);
            const double correction = (technology == ptSLA || min_z > SINKING_Z_THRESHOLD) ? -min_z : 0.0;
            if (correction != 0.0)
                object.translate_instance(instance_idx, Vec3d(0.0, 0.0, correction));
            on_update(object_idx, instance_idx, correction);
        }
        return !m_moved_instances.empty();
    }

private:
    Model& m_model;
    std::set<std::pair<int, int>> m_moved_instances;
};

} // namespace Slic3r::GUI

#endif
