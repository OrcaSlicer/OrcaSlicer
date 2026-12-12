/*******************************************************************************
* Author    :  Angus Johnson                                                   *
* Date      :  22 January 2025                                                 *
* Website   :  https://www.angusj.com                                          *
* Copyright :  Angus Johnson 2010-2025                                         *
* Purpose   :  Path Offset (Inflate/Shrink)                                    *
* License   :  https://www.boost.org/LICENSE_1_0.txt                           *
*******************************************************************************/

#ifndef CLIPPER_OFFSET_H_
#define CLIPPER_OFFSET_H_

#include "clipper.core.h"
#include "clipper.engine.h"
#include <optional>

namespace Clipper2Lib {

enum class JoinType { Square, Bevel, Round, Miter };
//Square : Joins are 'squared' at exactly the offset distance (more complex code)
//Bevel  : Similar to Square, but the offset distance varies with angle (simple code & faster)

enum class EndType {Polygon, Joined, Butt, Square, Round};
//Butt   : offsets both sides of a path, with square blunt ends
//Square : offsets both sides of a path, with square extended ends
//Round  : offsets both sides of a path, with round extended ends
//Joined : offsets both sides of a path, with joined ends
//Polygon: offsets only one side of a closed path

typedef std::function<double(const Path64& path, const PathD& path_normals, size_t curr_idx, size_t prev_idx)> DeltaCallback64;

class ClipperOffset {
private:

	class Group {
	public:
		Paths64 paths_in;
		// a path's area, exactly, as its sign and the high and low halves of twice its magnitude
		struct ExactArea
		{
			int sign = 0;
			std::pair<uint64_t, uint64_t> twice_magnitude;
			explicit ExactArea(const Path64& path);
		};
		std::vector<ExactArea> areas; // of each path in a polygon group
		size_t outer_idx = 0; // the largest closed path
		int outer_sign = 0; // sign of the largest closed path's area, 0 if none
		std::vector<bool> is_stray; // holes no outer encloses, empty if there are none
		bool is_reversed = false;
		bool out_of_range = false; // the input reached beyond the coordinate range, and paths_in holds it saturated
		JoinType join_type;
		EndType end_type;
		Group(const Paths64& _paths, JoinType _join_type, EndType _end_type);
		bool IsStray(size_t path_idx) const { return !is_stray.empty() && is_stray[path_idx]; }
	};

	int   error_code_ = 0;
	double delta_ = 0.0;
	double group_delta_ = 0.0;
	double temp_lim_ = 0.0;
	double steps_per_rad_ = 0.0;
	double step_sin_ = 0.0;
	double step_cos_ = 0.0;
	PathD norms;
	Path64 path_out;
	Paths64* solution = nullptr;
	PolyTree64* solution_tree = nullptr;
	std::vector<Group> groups_;
	JoinType join_type_ = JoinType::Bevel;

	double miter_limit_ = 0.0;
	double arc_tolerance_ = 0.0;
	bool preserve_collinear_ = false;
	bool reverse_solution_ = false;
	bool non_negative_input_ = false;
	bool clamp_to_range_ = false;
	bool concave_crossings_ = false;

#ifdef USINGZ
	ZCallback64 zCallback64_ = nullptr;
	void ZCB(const Point64& bot1, const Point64& top1,
		const Point64& bot2, const Point64& top2, Point64& ip);
#endif
	DeltaCallback64 deltaCallback64_ = nullptr;
	size_t CalcSolutionCapacity();
	void SetGroupOrientations();
	void DoBevel(const Path64& path, size_t j, size_t k);
	void DoSquare(const Path64& path, size_t j, size_t k);
	void DoMiter(const Path64& path, size_t j, size_t k, double cos_a);
	void DoRound(const Path64& path, size_t j, size_t k, double angle);
	void BuildNormals(const Path64& path);
	void SetArcSteps(double delta);
	bool CheckDelta(double& delta);
	bool FitToCoordRange(Paths64& paths);
	void OffsetPolygon(Group& group, const Path64& path);
	void OffsetPolygonCrossings(Group& group, const Path64& path);
	void OffsetOpenJoined(Group& group, const Path64& path);
	void OffsetOpenPath(Group& group, const Path64& path, EndType end_type);
	void OffsetPoint(Group& group, const Path64& path, size_t j, size_t k);
	void DoGroupOffset(Group &group);
	void InitClipper(Clipper64& c);
	void KeepGrownRegions();
	void ExecuteInternal(double delta);
public:
	explicit ClipperOffset(double miter_limit = 2.0,
		double arc_tolerance = 0.0,
		bool preserve_collinear = false,
		bool reverse_solution = false) :
		miter_limit_(miter_limit), arc_tolerance_(arc_tolerance),
		preserve_collinear_(preserve_collinear),
		reverse_solution_(reverse_solution) { }

	~ClipperOffset() { Clear(); }

	int ErrorCode() const { return error_code_; }
	// Orca: whether the last Execute() dropped a hole that had no vertex inside an outer.
	bool HasStrayPaths() const
	{
		for (const Group& g : groups_)
			if (!g.is_stray.empty()) return true;
		return false;
	}
	void AddPath(const Path64& path, JoinType jt_, EndType et_);
	void AddPaths(const Paths64& paths, JoinType jt_, EndType et_);
	void Clear() { groups_.clear(); norms.clear(); }
	
	void Execute(double delta, Paths64& sols_64);
	void Execute(double delta, PolyTree64& polytree);
	void Execute(DeltaCallback64 delta_cb, Paths64& paths);

	double MiterLimit() const { return miter_limit_; }
	void MiterLimit(double miter_limit) { miter_limit_ = miter_limit; }

	//ArcTolerance: needed for rounded offsets (See offset_triginometry2.svg)
	double ArcTolerance() const { return arc_tolerance_; }
	void ArcTolerance(double arc_tolerance) { arc_tolerance_ = arc_tolerance; }

	bool PreserveCollinear() const { return preserve_collinear_; }
	void PreserveCollinear(bool preserve_collinear){preserve_collinear_ = preserve_collinear;}
	
	bool ReverseSolution() const { return reverse_solution_; }
	void ReverseSolution(bool reverse_solution) {reverse_solution_ = reverse_solution;}

	// Enable only when the combined input winds nowhere negatively after group orientation, as for any boolean
	// result. Growing round offsets then emit some concave joins as the single point where their offset edges
	// cross. That rounds differently, so boundaries may move by about a unit and features narrower than that may
	// open or close. Under USINGZ, output z values and z callback invocations may differ.
	bool NonNegativeInput() const { return non_negative_input_; }
	void NonNegativeInput(bool non_negative_input) { non_negative_input_ = non_negative_input; }

	// Enable to clamp what would otherwise fail with range_error_i. A delta whose magnitude reaches MAX_COORD, from
	// Execute or the delta callback, keeps its sign at the largest magnitude below MAX_COORD. Input and output
	// coordinates beyond MIN_COORD or MAX_COORD saturate to that limit, which can cut across the region where an edge
	// left the range. Arc steps are capped at a rate of 2^20 per full circle, so arcs can be coarser than ArcTolerance
	// asks. A NaN delta can't be clamped and still fails.
	bool ClampToRange() const { return clamp_to_range_; }
	void ClampToRange(bool clamp_to_range) { clamp_to_range_ = clamp_to_range; }

#ifdef USINGZ
	void SetZCallback(ZCallback64 cb) { zCallback64_ = cb; }
#endif
	void SetDeltaCallback(DeltaCallback64 cb) { deltaCallback64_ = cb; }

};

}
#endif /* CLIPPER_OFFSET_H_ */
