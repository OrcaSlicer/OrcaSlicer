#ifndef libslic3r_SeamPlacer_hpp_
#define libslic3r_SeamPlacer_hpp_

#include <cstddef>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>
#include <algorithm>
#include <memory>
#include <atomic>
#include <string>

#include "libslic3r/Point.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/KDTreeIndirect.hpp"

namespace Slic3r {

class PrintObject;
namespace SeamContour { class Resolver; }
namespace PreciseSeam { struct PreciseSeamWarnings; }
class ExtrusionLoop;
class Print;
class Layer;

namespace EdgeGrid {
class Grid;
}

namespace SeamPlacerImpl {


struct GlobalModelInfo;
struct SeamComparator;

enum class EnforcedBlockedSeamPoint {
  Blocked = 0,
  Neutral = 1,
  Enforced = 2,
};

// struct representing single perimeter loop
struct Perimeter {
  bool is_hole = false; // Preserve boundary type before candidate polygons become CCW.
  bool contour_reliable = false; // Open paths must retain the legacy continuation search.
  size_t contour_index = 0;
  size_t start_index{};
  size_t end_index{}; //exclusive (one-past-the-end)
  size_t seam_index{};
  float flow_width{};
  // Print region of the loop, -1 for the placeholder of an empty layer.
  int region_id{-1};
  // Enforced candidates span the painted ranges exactly, their ends included, instead of reaching flow_width
  // around the paint.
  bool exact_enforced_ends = false;
  // Red paint is reconstructed on the contour; its edge samples remain Blocked.
  bool exact_blocked_ends = false;

  // Alignment and Random may store a final position here, then set finalized. It lies on the perimeter polygon,
  // though not necessarily at a candidate point.
  bool finalized = false;
  Vec3f final_seam_position = Vec3f::Zero();

  // Stores precise seam coordinates found by Precise Seam modifiers
  std::optional<Vec3f> precise_seam_point;
  size_t precise_seam_index{};
};

//Struct over which all processing of perimeters is done. For each perimeter point, its respective candidate is created,
// then all the needed attributes are computed and finally, for each perimeter one point is chosen as seam.
// This seam position can be then further aligned
struct SeamCandidate {
  SeamCandidate(const Vec3f &pos, Perimeter &perimeter,
                float local_ccw_angle,
                EnforcedBlockedSeamPoint type) :
                                                 position(pos), perimeter(perimeter), visibility(0.0f), overhang(0.0f), embedded_distance(0.0f), local_ccw_angle(
                                                                                                                                                     local_ccw_angle), type(type), central_enforcer(false) {
  }
  const Vec3f position;
  // pointer to Perimeter loop of this point. It is shared across all points of the loop
  Perimeter &perimeter;
  float visibility;
  float overhang;
  float unsupported_dist;
  // distance inside the merged layer regions, for detecting perimeter points which are hidden indside the print (e.g. multimaterial join)
  // Negative sign means inside the print, comes from EdgeGrid structure
  float embedded_distance;
  float local_ccw_angle;
  EnforcedBlockedSeamPoint type;
  bool central_enforcer; //marks this candidate as central point of enforced segment on the perimeter - important for alignment
};

struct SeamCandidateCoordinateFunctor {
  SeamCandidateCoordinateFunctor(const std::vector<SeamCandidate> &seam_candidates) :
                                                                                      seam_candidates(seam_candidates) {
  }
  const std::vector<SeamCandidate> &seam_candidates;
  float operator()(size_t index, size_t dim) const {
    return seam_candidates[index].position[dim];
  }
};

// Seam alignment helpers, declared here for the tests.
float enforced_corner_influence(const std::vector<SeamCandidate> &points, size_t index, float protect, float fade_end);
Vec3f place_on_loop(const std::vector<SeamCandidate> &points, size_t index, const Vec3f &target);
} // namespace SeamPlacerImpl

struct PrintObjectSeamData
{
  using SeamCandidatesTree = KDTreeIndirect<3, float, SeamPlacerImpl::SeamCandidateCoordinateFunctor>;

  struct LayerSeams
  {
    Slic3r::deque<SeamPlacerImpl::Perimeter> perimeters;
    std::vector<SeamPlacerImpl::SeamCandidate> points;
    std::unique_ptr<SeamCandidatesTree> points_tree;
    // Multi nozzle diameter: this layer was swallowed by a merged band, its walls are extruded by the band top
    // above it. It owns no perimeter to align a seam string against, only the placeholder of an empty layer.
    bool merged_out { false };
    // Print regions swallowed on this layer. A band suppresses the complete layer region, so this is region based
    // rather than tested against the band outline, which a seam on the wall centerline may lie just outside of.
    std::vector<int> merged_out_region_ids;

    // True when this region emits no wall on the layer because its extrusion belongs to a band top.
    bool swallowed_in_region(int region_id) const
    {
      return this->merged_out ||
             std::find(merged_out_region_ids.begin(), merged_out_region_ids.end(), region_id) != merged_out_region_ids.end();
    }
  };
  // Map of PrintObjects (PO) -> vector of layers of PO -> vector of perimeter
  std::vector<LayerSeams> layers;
  // Map of PrintObjects (PO) -> vector of layers of PO -> unique_ptr to KD
  // tree of all points of the given layer

  // Indicates presence of strong Precise Seam modifiers (CENTER/LEFT/RIGHT) for this object
  bool has_precise_seam_strong_volumes = false;

  void clear()
  {
    layers.clear();
  }
};

class SeamPlacer {
public:
  // Number of samples generated on the mesh. There are sqr_rays_per_sample_point*sqr_rays_per_sample_point rays casted from each samples
  static constexpr size_t raycasting_visibility_samples_count = 30000;
  static constexpr size_t fast_decimation_triangle_count_target = 16000;
  //square of number of rays per sample point
  static constexpr size_t sqr_rays_per_sample_point = 5;

  // snapping angle - angles larger than this value will be snapped to during seam painting
  static constexpr float sharp_angle_snapping_threshold = 55.0f * float(PI) / 180.0f;
  // overhang angle for seam placement that still yields good results, in degrees, measured from vertical direction
  static constexpr float overhang_angle_threshold = 45.0f * float(PI) / 180.0f;

  // determines angle importance compared to visibility ( neutral value is 1.0f. )
  static constexpr float angle_importance_aligned = 0.6f;
  static constexpr float angle_importance_nearest = 1.0f; // use much higher angle importance for nearest mode, to combat the visibility info noise

  // For long polygon sides, if they are close to the custom seam drawings, they are oversampled with this step size
  static constexpr float enforcer_oversampling_distance = 0.2f;

  // When searching for seam clusters for alignment:
  // following value describes, how much worse score can point have and still be picked into seam cluster instead of original seam point on the same layer
  static constexpr float seam_align_score_tolerance = 0.3f;
  // seam_align_tolerable_dist_factor - how far to search for seam from current position, final dist is seam_align_tolerable_dist_factor * flow_width
  static constexpr float seam_align_tolerable_dist_factor = 4.0f;
  // minimum number of seams needed in cluster to make alignment happen
  static constexpr size_t seam_align_minimum_string_seams = 6;
  // millimeters covered by spline; determines number of splines for the given string
  static constexpr size_t seam_align_mm_per_segment = 4.0f;

  //The following data structures hold all perimeter points for all PrintObject.
  std::unordered_map<const PrintObject*, PrintObjectSeamData> m_seam_per_object;

  void init(const Print &print, std::function<void(void)> throw_if_canceled_func);

  // Precise Seam user warning prepared by the last init(), empty if there is none. init() does not
  // change the Print: the caller issues the warning where a print step is active (G-code export).
  const std::string &precise_seam_warning() const { return m_precise_seam_warning; }

  // Outer walls whose seam was already placed, and whether the last wall printed on each runs counter-clockwise.
  using PlacedOuterWalls = std::unordered_map<const SeamPlacerImpl::Perimeter*, bool>;

  // next_loop is the wall printed after this one, if it is a loop.
  void place_seam(const Layer *layer, ExtrusionLoop &loop, const Point &last_pos, float& overhang,
                  PlacedOuterWalls &placed_outer_walls, const ExtrusionLoop *next_loop = nullptr) const;
private:
  std::string m_precise_seam_warning;

  void gather_seam_candidates(const PrintObject *po, const SeamPlacerImpl::GlobalModelInfo &global_model_info,
                              PreciseSeam::PreciseSeamWarnings* warnings = nullptr);
  void calculate_candidates_visibility(const PrintObject *po,
                                       const SeamPlacerImpl::GlobalModelInfo &global_model_info);
  void calculate_overhangs_and_layer_embedding(const PrintObject *po);
  void align_seam_points(const PrintObject *po, const SeamPlacerImpl::SeamComparator &comparator,
                         const std::function<void()> &throw_if_canceled);
  // Results of find_next_seam_in_layer() by layer, point, direction and search radius, shared by the alternative string starts.
  using NextSeams = std::map<std::tuple<size_t, size_t, int, float>, std::optional<std::pair<size_t, size_t>>>;
  std::vector<std::pair<size_t, size_t>> find_seam_string(const PrintObject *po,
                                                          std::pair<size_t, size_t> start_seam,
                                                          const SeamPlacerImpl::SeamComparator &comparator,
                                                          NextSeams &next_seams,
                                                          const SeamContour::Resolver *contours = nullptr) const;
  std::optional<std::pair<size_t, size_t>> find_next_seam_in_layer(
      const std::vector<PrintObjectSeamData::LayerSeams> &layers,
      const Vec3f& projected_position,
      const size_t layer_idx, const float max_distance,
      const SeamPlacerImpl::SeamComparator &comparator,
      const SeamContour::Resolver *contours = nullptr,
      std::pair<size_t, size_t> previous = {},
      // Multi nozzle diameter: only loops of this print region continue the string, -1 for any.
      int region_id = -1) const;
};

} // namespace Slic3r

#endif // libslic3r_SeamPlacer_hpp_
