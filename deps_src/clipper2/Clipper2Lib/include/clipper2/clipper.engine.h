/*******************************************************************************
* Author    :  Angus Johnson                                                   *
* Date      :  17 September 2024                                               *
* Website   :  https://www.angusj.com                                          *
* Copyright :  Angus Johnson 2010-2024                                         *
* Purpose   :  This is the main polygon clipping module                        *
* License   :  https://www.boost.org/LICENSE_1_0.txt                           *
*******************************************************************************/

#ifndef CLIPPER_ENGINE_H
#define CLIPPER_ENGINE_H

#include "clipper2/clipper.core.h"
#include <queue>
#include <functional>
#include <memory>
#include <cstddef>
#include <new>
#include <utility>

namespace Clipper2Lib {

	struct Scanline;
	struct IntersectNode;
	struct Active;
	struct Vertex;
	struct LocalMinima;
	struct OutRec;
	struct HorzSegment;

	//Note: all clipping operations except for Difference are commutative.
	enum class ClipType { NoClip, Intersection, Union, Difference, Xor };

	enum class PathType { Subject, Clip };
	enum class JoinWith { NoJoin, Left, Right };

	enum class VertexFlags : uint32_t {
		Empty = 0, OpenStart = 1, OpenEnd = 2, LocalMax = 4, LocalMin = 8
	};

	constexpr enum VertexFlags operator &(enum VertexFlags a, enum VertexFlags b)
	{
		return (enum VertexFlags)(uint32_t(a) & uint32_t(b));
	}

	constexpr enum VertexFlags operator |(enum VertexFlags a, enum VertexFlags b)
	{
		return (enum VertexFlags)(uint32_t(a) | uint32_t(b));
	}

	struct Vertex {
		Point64 pt;
		Vertex* next = nullptr;
		Vertex* prev = nullptr;
		VertexFlags flags = VertexFlags::Empty;
	};

	struct OutPt {
		Point64 pt;
		OutPt*	next = nullptr;
		OutPt*	prev = nullptr;
		OutRec* outrec;
		HorzSegment* horz = nullptr;

		OutPt(const Point64& pt_, OutRec* outrec_): pt(pt_), outrec(outrec_) {
			next = this;
			prev = this;
		}
	};

	// Buckets a ring's edges into horizontal Y stripes so a PIP query only scans the
	// stripe spanning pt.y (~O(sqrt n) vs O(n)). After KiCad's POLY_YSTRIPES_INDEX.
	struct StripeIndex {
		void BuildFromPath(const Path64& path);
		void BuildFromRing(const OutPt* op);
		PointInPolygonResult PointInPolygon(const Point64& pt) const;
		size_t EdgeCount() const { return edges_.size(); }
		bool Empty() const { return edges_.empty(); }

	private:
		struct StripeEdge { Point64 a; Point64 b; };
		void Build(std::vector<StripeEdge>&& edges);
		int YToStripe(int64_t y) const;

		std::vector<StripeEdge> edges_;
		std::vector<std::vector<int32_t>> stripes_;
		int64_t y_min_ = 0;
		int64_t stripe_height_ = 1;
		int stripe_count_ = 1;
	};

	class PolyPath;
	class PolyPath64;
	class PolyPathD;
	using PolyTree64 = PolyPath64;
	using PolyTreeD = PolyPathD;

	struct OutRec;
	typedef Vector<OutRec*> OutRecList;  // Orca: scalable allocator

	//OutRec: contains a path in the clipping solution. Edges in the AEL will
	//have OutRec pointers assigned when they form part of the clipping solution.
	struct OutRec {
		size_t idx = 0;
		OutRec* owner = nullptr;
		Active* front_edge = nullptr;
		Active* back_edge = nullptr;
		OutPt* pts = nullptr;
		PolyPath* polypath = nullptr;
		OutRecList* splits = nullptr;
		OutRec* recursive_split = nullptr;
		Rect64 bounds = {};
		Path64 path;
		bool is_open = false;
		// a loop split off as a twist lies inside its owner, and is pending until judged
		bool is_twist = false;
		bool is_pending = false;
		// the sweep's type for a ring it closed, until a split or redirect makes it stale
		bool is_sweep_ring = false;
		bool is_sweep_outer = false;
		// placed where the sweep nests it, so rings the sweep put beside it can share its parent
		bool nests_as_sweep = false;
		// joined into its owner before closing, so the sweep nests rings beside it as beside its owner
		bool is_joined = false;
		// emptied other than by a join, so its owner doesn't stand in for it
		bool is_disposed = false;
		// Lazily built during PolyTree nesting; only valid once pts is stable.
		std::unique_ptr<StripeIndex> pip_index;

		~OutRec() {
			if (splits) delete splits;
			// nb: don't delete the split pointers
			// as these are owned by ClipperBase's outrec_list_
		}
	};

	///////////////////////////////////////////////////////////////////
	//Important: UP and DOWN here are premised on Y-axis positive down
	//displays, which is the orientation used in Clipper's development.
	///////////////////////////////////////////////////////////////////

	//Many scanbeams walk the whole AEL, and the others walk parts of it, so ClipperBase starts each
	//Active on a 64-byte boundary. On 64-bit builds next_in_ael and the inputs to TopX fit in the first
	//64 bytes, and next_at_top follows them.
	struct Active {
		//AEL: 'active edge list' (Vatti's AET - active edge table)
		//     a linked list of all edges (from left to right) that are present
		//     (or 'active') within the current scanbeam (a horizontal 'beam' that
		//     sweeps from bottom to top over the paths in the clipping operation).
		Active* next_in_ael = nullptr;
		//current (updated at every new scanline). Orca: tracked meetings. While ClipperBase tracks them,
		//only for horizontals and near a crossing: read it through ClipperBase::CurrX() then.
		int64_t curr_x = 0;
		double dx = 0.0;
		Point64 bot;
		Point64 top;
		Active* next_at_top = nullptr;  // see ClipperBase::top_edges_
		Active* prev_in_ael = nullptr;
		int wind_dx = 1;			//1 or -1 depending on winding direction
		int wind_cnt = 0;
		int wind_cnt2 = 0;		//winding count of the opposite polytype
		bool is_left_bound = false;
		JoinWith join_with = JoinWith::NoJoin;
		//next horizontal waiting to be processed (see PushHorz)
		Active* next_in_sel = nullptr;
		Active* jump = nullptr;  // links deleted Actives on free_actives_
		OutRec* outrec = nullptr;
		Vertex* vertex_top = nullptr;
		LocalMinima* local_min = nullptr;  // the bottom of an edge 'bound' (also Vatti)
		// Orca: tracked meetings. While ClipperBase tracks them: the next scanline at which this edge
		// and the next one in the AEL may be found out of order,
		int64_t meet_y = (std::numeric_limits<int64_t>::min)();
		// whether that scanline is to be worked out, being in changed_edges_,
		bool is_changed = false;
		// whether the two are out of order at the scanline reached, being in crossed_edges_,
		bool is_crossed = false;
		// and whether the edge lies in the part of the AEL around a crossing that is sorted.
		bool is_near = false;
	};

	// Orca: tracked meetings. An edge and a scanline that concerns it.
	struct EdgeEvent {
		int64_t y;
		Active* edge;
		bool operator<(const EdgeEvent& other) const { return y < other.y; }
	};
	typedef std::priority_queue<EdgeEvent, Vector<EdgeEvent>> EdgeEventQueue;

	struct LocalMinima {
		Vertex* vertex;
		PathType polytype;
		bool is_open;
		LocalMinima(Vertex* v, PathType pt, bool open) :
			vertex(v), polytype(pt), is_open(open){}
	};

	struct IntersectNode {
		Point64 pt;
		Active* edge1;
		Active* edge2;
		IntersectNode() : pt(Point64(0,0)), edge1(NULL), edge2(NULL) {}
			IntersectNode(Active* e1, Active* e2, Point64& pt_) :
			pt(pt_), edge1(e1), edge2(e2) {}
	};

	struct HorzSegment {
		OutPt* left_op;
		OutPt* right_op = nullptr;
		bool left_to_right = true;
		HorzSegment() : left_op(nullptr) { }
		explicit HorzSegment(OutPt* op) : left_op(op) { }
	};

	struct HorzJoin {
		OutPt* op1 = nullptr;
		OutPt* op2 = nullptr;
		HorzJoin() {}
		explicit HorzJoin(OutPt* ltr, OutPt* rtl) : op1(ltr), op2(rtl) { }
	};

	// Orca: edge runs. Some edges in a row of an input path or an output ring, from node to node,
	// starting at first.
	template <typename Node>
	struct EdgeRun {
		const Node* first;
		size_t count;
		Rect64 bounds;
		PathType polytype;  // of an input path
	};

	// Orca: edge runs. Where those of an output ring lie in a list, and what's known about its points.
	struct RingRuns {
		Rect64 bounds = InvalidRect64;
		size_t first = 0;
		size_t count = 0;
		bool is_known = false;
		bool is_in_range = true;
	};

	// a y range of input that the sweep crosses without the active edge list emptying
	struct SweepBand {
		int64_t top;
		int64_t bottom;
		bool is_small;
	};

#ifdef USINGZ
	// Z callbacks must not change the floating point rounding mode because
	// edge positions rounded before a callback can be reused after it. They
	// must not add input to, clear or execute the running clipper either.
	typedef std::function<void(const Point64& e1bot, const Point64& e1top,
		const Point64& e2bot, const Point64& e2top, Point64& pt)> ZCallback64;

	typedef std::function<void(const PointD& e1bot, const PointD& e1top,
		const PointD& e2bot, const PointD& e2top, PointD& pt)> ZCallbackD;
#endif

	// Orca: scalable allocator, for these lists and for those of the classes below
	typedef Vector<HorzSegment> HorzSegmentList;
	typedef Vector<Vertex> VertexList;
	typedef Vector<LocalMinima> LocalMinimaList;
	typedef Vector<IntersectNode> IntersectNodeList;

	// Arena -------------------------------------------------------------------

	//A chunked bump allocator for the objects created while clipping. Objects
	//never move once allocated, and Release frees them all at once without
	//running their destructors. Objects can be taken from either end of the
	//current chunk's free space, which keeps two kinds of object apart.
	class Arena {
	private:
		struct Chunk { Chunk* prev; size_t size; };
		Chunk* chunks_ = nullptr;
		char* front_ = nullptr;
		char* back_ = nullptr;
		void AddChunk(size_t min_free_size);

		void* AllocateAtFront(size_t size, size_t align)
		{
			uintptr_t p = (reinterpret_cast<uintptr_t>(front_) + align - 1) & ~uintptr_t(align - 1);

			if (p + size <= reinterpret_cast<uintptr_t>(back_))
			{
				front_ = reinterpret_cast<char*>(p + size);
				return reinterpret_cast<void*>(p);
			}

			AddChunk(size + align);
			return AllocateAtFront(size, align);
		}

		void* AllocateAtBack(size_t size, size_t align)
		{
			uintptr_t front = reinterpret_cast<uintptr_t>(front_);
			uintptr_t back = reinterpret_cast<uintptr_t>(back_);

			if (back - front >= size)
			{
				uintptr_t p = (back - size) & ~uintptr_t(align - 1);

				if (p >= front)
				{
					back_ = reinterpret_cast<char*>(p);
					return reinterpret_cast<void*>(p);
				}
			}

			AddChunk(size + align);
			return AllocateAtBack(size, align);
		}
	public:
		Arena() = default;
		Arena(const Arena&) = delete;
		Arena& operator=(const Arena&) = delete;
		~Arena() { Release(); }

		template <typename T, size_t Align = alignof(T), typename... Args>
		T* New(Args&&... args)
		{
			static_assert(alignof(T) <= alignof(std::max_align_t), "over-aligned type");
			static_assert(Align >= alignof(T) && (Align & (Align - 1)) == 0, "bad alignment");
			return new (AllocateAtFront(sizeof(T), Align)) T(std::forward<Args>(args)...);
		}

		template <typename T, typename... Args>
		T* NewAtBack(Args&&... args)
		{
			static_assert(alignof(T) <= alignof(std::max_align_t), "over-aligned type");
			return new (AllocateAtBack(sizeof(T), alignof(T))) T(std::forward<Args>(args)...);
		}

		void Release();
	};

	// ReuseableDataContainer64 ------------------------------------------------

	class ReuseableDataContainer64 {
	private:
		friend class ClipperBase;
		LocalMinimaList minima_list_;
		Vector<VertexList> vertex_lists_;
	public:
		ReuseableDataContainer64() = default;
		ReuseableDataContainer64(const ReuseableDataContainer64&) = delete;
		ReuseableDataContainer64& operator=(const ReuseableDataContainer64&) = delete;
		virtual ~ReuseableDataContainer64();
		void Clear();
		void AddPaths(const Paths64& paths, PathType polytype, bool is_open);
	};

	// ClipperBase -------------------------------------------------------------

	class ClipperBase {
	private:
		ClipType cliptype_ = ClipType::NoClip;
		FillRule fillrule_ = FillRule::EvenOdd;
		FillRule fillpos = FillRule::Positive;
		int64_t bot_y_ = 0;
		// Every active edge's curr_x is already TopX(top_y). Set by DoIntersections
		// and only valid for the DoTopOfScanbeam call that immediately follows it.
		bool curr_x_at_top_ = false;
		bool minima_list_sorted_ = false;
		bool using_polytree_ = false;
		Vector<SweepBand> sweep_bands_;
		Active* actives_ = nullptr;
		Active *sel_ = nullptr;
		//OutPts, OutRecs and Actives live here until CleanUp. Deleted Actives
		//are recycled through free_actives_, chained by their jump pointers.
		Arena arena_;
		Active* free_actives_ = nullptr;
		LocalMinimaList minima_list_;		//Actives point into this, so it mustn't grow during Execute
		LocalMinimaList::iterator current_locmin_iter_;
		// Orca: scanline list. The y of the local minima at current_locmin_iter_, if there is one.
		bool has_locmin_ = false;
		int64_t locmin_y_ = 0;
		Vector<VertexList> vertex_lists_;
		// Orca: scanline list. The scanlines at the tops of the active edges, the next one last, but for
		// those still to be merged in.
		Vector<int64_t> scanline_list_;
		Vector<int64_t> new_scanlines_;
		// Orca: tracked meetings. With many active edges the sweep walks them all only where that is cheaper
		// (see DoIntersections). Otherwise it keeps for each pair of neighbours the next scanline at which they
		// may be out of order, and works out positions where they are read (see CurrX). The solution is the
		// same, point by point.
		bool is_tracking_ = false;
		size_t active_count_ = 0;
		int64_t scan_y_ = 0;  // the scanline at which CurrX() gives positions
		// what tracking cost of late, less what it saved, in walks of one edge, and no less than 0
		int64_t tracking_loss_ = 0;
		// how many edges more to walk before tracking again, and for how many scanbeams to walk the next time
		int64_t edges_to_walk_ = 0;
		int64_t beams_to_walk_ = 0;
		// the tops of the active edges, in place of scanline_list_
		EdgeEventQueue edge_tops_;
		// the edges ending at the scanline popped last, in no order until SortEndingEdges
		Vector<Active*> ending_edges_;
		EdgeEventQueue meetings_;
		Vector<Active*> changed_edges_;
		Vector<Active*> crossed_edges_;
		IntersectNodeList intersect_nodes_;
		//AEL positions [lo, hi), starting at edge 'first', whose curr_x order is broken. Edges outside
		//every window are already in place.
		struct SelWindow { size_t lo; size_t hi; int64_t max_x; Active* first; };
		Vector<Active*> sel_order_;
		Vector<SelWindow> sel_windows_;
		// Edges ending at the top of the scanbeam, chained in AEL order through next_at_top.
		// Used only by the sorted-beam DoTopOfScanbeam that follows.
		Active* top_edges_ = nullptr;
        HorzSegmentList horz_seg_list_;
		Vector<HorzJoin> horz_join_list_;
		void Reset();
		inline void InsertScanline(Active& e);
		inline int64_t CurrX(const Active& e) const;  // Orca: tracked meetings
		inline bool IsValidAelOrder(const Active& resident, const Active& newcomer) const;
		inline void InsertRightEdge(Active& e, Active& e2);
		// Orca: tracked meetings and scanline list, down to SetLocalMinima()
		inline void MarkChanged(Active* e);
		void AddChangedEdge(Active& e);
		void InsertEdgeTop(Active& e);
		int64_t TrackedX(const Active& e) const;
		void MergeNewScanlines();
		bool PopEdgeTops(int64_t& y);
		void SetMeeting(Active& e, int64_t y);
		void StartTracking(int64_t top_y);
		void StopTracking();
		void ResetTracking();
		bool FindCrossedEdges(int64_t top_y);
		bool BuildNearIntersectList(int64_t top_y);
		void SortEndingEdges(int64_t y);
		inline void SetLocalMinima(LocalMinimaList::iterator iter);
		// A y that comes from a local minima isn't consumed here. It stays pending
		// until PopLocalMinima, so InsertLocalMinimaIntoAEL must run before the next pop.
		inline bool PopScanline(int64_t &y);
		inline bool PopLocalMinima(int64_t y, LocalMinima*& local_minima);
		void DisposeAllOutRecs();
		void DisposeVerticesAndLocalMinima();
		// Orca: set by IsTwistARegion on its first use, since it asks again and again about the few edges
		// near one loop or another. A ring's entry in ring_runs_, by OutRec::idx, lasts until
		// CleanCollinear changes the ring.
		Vector<EdgeRun<Vertex>> input_runs_;
		Vector<EdgeRun<OutPt>> output_runs_;
		Vector<RingRuns> ring_runs_;
		bool is_input_in_range_ = true;
		void FindInputRuns();
		const RingRuns& GetRingRuns(const OutRec* ring);
		inline Active* NewActive();
		inline OutPt* NewOutPt(const Point64& pt, OutRec* outrec);
		inline OutPt* DuplicateOp(OutPt* op, bool insert_after);
		bool IsContributingClosed(const Active &e) const;
		inline bool IsContributingOpen(const Active &e) const;
		inline bool CheckBoundsImpl(OutRec* outrec);
		void SetWindCountForClosedPathEdge(Active &edge);
		void SetWindCountForOpenPathEdge(Active &e);
		void InsertLocalMinimaIntoAEL(int64_t bot_y);
		void InsertLeftEdge(Active &e, Active* finger);
		inline void PushHorz(Active &e);
		inline bool PopHorz(Active *&e);
		inline OutPt* StartOpenPath(Active &e, const Point64& pt);
		inline void UpdateEdgeIntoAEL(Active *e);
		void IntersectEdges(Active &e1, Active &e2, const Point64& pt);
		inline void DeleteFromAEL(Active &e);
		void AddToSelWindow(Active& e, size_t i, int64_t max_x);
		inline bool AdjustCurrXAndFindSelWindows(const int64_t top_y);
		void DoIntersections(const int64_t top_y);
		void AddNewIntersectNode(Active &e1, Active &e2, const int64_t top_y);
		bool BuildIntersectList(const int64_t top_y);
		inline void MergeSelRange(size_t lo, size_t mid, size_t hi, const int64_t top_y);
		void ProcessIntersectList();
		void SwapPositionsInAEL(Active& edge1, Active& edge2);
		OutRec* NewOutRec();
		OutPt* AddOutPt(const Active &e, const Point64& pt);
		OutPt* AddLocalMinPoly(Active &e1, Active &e2,
			const Point64& pt, bool is_new = false);
		OutPt* AddLocalMaxPoly(Active &e1, Active &e2, const Point64& pt);
		void DoHorizontal(Active &horz);
		bool ResetHorzDirection(const Active &horz, const Vertex* max_vertex,
			int64_t &horz_left, int64_t &horz_right);
		void DoTopOfScanbeam(const int64_t top_y);
		inline void DoIntermediateVertex(Active& e);
		Active *DoMaxima(Active &e);
		void JoinOutrecPaths(Active &e1, Active &e2);
		void FixSelfIntersects(OutRec* outrec);
		bool IsTwistARegion(OutRec* twist, OutRec** waits_for = nullptr);
		void DoSplitOp(OutRec* outRec, OutPt* splitOp);

		inline void AddTrialHorzJoin(OutPt* op);
		void ConvertHorzSegsToJoins();
		void ProcessHorzJoins();

		void Split(Active& e, const Point64& pt);
		inline void CheckJoinLeft(Active& e,
			const Point64& pt, bool check_curr_x = false);
		inline void CheckJoinRight(Active& e,
			const Point64& pt, bool check_curr_x = false);
#ifdef USINGZ
		// points allocated while a crossing is processed that no ordinary SetZ has reached
		bool collect_crossing_ops_ = false;
		Vector<OutPt*> crossing_ops_;
		void SetCrossingZ(const Active& e1, const Active& e2);
#endif
	protected:
		bool preserve_collinear_ = true;
		bool reverse_solution_ = false;
		int error_code_ = 0;
		bool has_open_paths_ = false;
		bool succeeded_ = true;

		// Ring edge count below which index build does not pay off; brute force instead.
		// 64 is an empirical break-even.
		size_t pip_index_threshold_ = 64;
		OutRecList outrec_list_; //pointers in case list memory reallocated
		bool ExecuteInternal(ClipType ct, FillRule ft, bool use_polytrees);
		void CleanCollinear(OutRec* outrec);
		bool CheckBounds(OutRec* outrec);
		bool CheckSplitOwner(OutRec* outrec, OutRecList* splits, OutRec* skip_owner);
		bool IsInputSmall(const OutRec* outrec);
		void CheckSweepOwner(OutRec* outrec, OutRec* sweep_owner, PolyPath* polypath);
		void RecursiveCheckOwners(OutRec* outrec, PolyPath* polypath);
#ifdef USINGZ
		ZCallback64 zCallback_ = nullptr;
		void SetZ(const Active& e1, const Active& e2, Point64& pt);
#endif
		void CleanUp();  // unlike Clear, CleanUp preserves added paths
		//Calls CleanUp when an Execute call returns or throws, so a clipper
		//is never left holding the state of an unfinished operation.
		struct CleanUpOnExit {
			ClipperBase& clipper;
			~CleanUpOnExit() { clipper.CleanUp(); }
		};
		void AddPath(const Path64& path, PathType polytype, bool is_open);
		void AddPaths(const Paths64& paths, PathType polytype, bool is_open);
	public:
		virtual ~ClipperBase();
		int ErrorCode() const { return error_code_; }
		void PreserveCollinear(bool val) { preserve_collinear_ = val; }
		bool PreserveCollinear() const { return preserve_collinear_;}
		void ReverseSolution(bool val) { reverse_solution_ = val; }
		bool ReverseSolution() const { return reverse_solution_; }

		// Testing knob. High forces brute-force nesting, low forces stripe indexing.
		void PipIndexThreshold(size_t val) { pip_index_threshold_ = val; }
		size_t PipIndexThreshold() const { return pip_index_threshold_; }
		void Clear();
		void AddReuseableData(const ReuseableDataContainer64& reuseable_data);
#ifdef USINGZ
		int64_t DefaultZ = 0;
#endif
	};

	// PolyPath / PolyTree --------------------------------------------------------

	//PolyTree: is intended as a READ-ONLY data structure for CLOSED paths returned
	//by clipping operations. While this structure is more complex than the
	//alternative Paths structure, it does preserve path 'ownership' - ie those
	//paths that contain (or own) other paths. This will be useful to some users.

	class PolyPath {
	protected:
		PolyPath* parent_;
	public:
		PolyPath(PolyPath* parent = nullptr): parent_(parent){}
		virtual ~PolyPath() {}
		//https://en.cppreference.com/w/cpp/language/rule_of_three
		PolyPath(const PolyPath&) = delete;
		PolyPath& operator=(const PolyPath&) = delete;

		unsigned Level() const
		{
			unsigned result = 0;
			const PolyPath* p = parent_;
			while (p) { ++result; p = p->parent_; }
			return result;
		}

		virtual PolyPath* AddChild(const Path64& path) = 0;

		virtual void Clear() = 0;
		virtual size_t Count() const { return 0; }

		const PolyPath* Parent() const { return parent_; }

		bool IsHole() const
		{
			unsigned lvl = Level();
			//Even levels except level 0
			return lvl && !(lvl & 1);
		}
	};

	typedef typename std::vector<std::unique_ptr<PolyPath64>> PolyPath64List;
	typedef typename std::vector<std::unique_ptr<PolyPathD>>  PolyPathDList;

	class PolyPath64 : public PolyPath {
	private:
		PolyPath64List childs_;
		Path64 polygon_;
	public:
		explicit PolyPath64(PolyPath64* parent = nullptr) : PolyPath(parent) {}
		explicit PolyPath64(PolyPath64* parent, const Path64& path) : PolyPath(parent) { polygon_ = path; }

		~PolyPath64() override {
			childs_.resize(0);
		}

		PolyPath64* operator [] (size_t index) const
		{
			return childs_[index].get(); //std::unique_ptr
		}

		PolyPath64* Child(size_t index) const
		{
			return childs_[index].get();
		}

		PolyPath64List::const_iterator begin() const { return childs_.cbegin(); }
		PolyPath64List::const_iterator end() const { return childs_.cend(); }

		PolyPath64* AddChild(const Path64& path) override
		{
			return childs_.emplace_back(std::make_unique<PolyPath64>(this, path)).get();
		}

		void Clear() override
		{
			childs_.resize(0);
		}

		size_t Count() const override
		{
			return childs_.size();
		}

		const Path64& Polygon() const { return polygon_; }

		double Area() const
		{
			return std::accumulate(childs_.cbegin(), childs_.cend(),
				Clipper2Lib::Area<int64_t>(polygon_),
				[](double a, const auto& child) {return a + child->Area(); });
		}

	};

	class PolyPathD : public PolyPath {
	private:
		PolyPathDList childs_;
		double scale_;
		PathD polygon_;
	public:
		explicit PolyPathD(PolyPathD* parent = nullptr) : PolyPath(parent)
		{
			scale_ = parent ? parent->scale_ : 1.0;
		}

		explicit PolyPathD(PolyPathD* parent, const Path64& path) : PolyPath(parent)
		{
			scale_ = parent ? parent->scale_ : 1.0;
			int error_code = 0;
			polygon_ = ScalePath<double, int64_t>(path, scale_, error_code);
		}

		explicit PolyPathD(PolyPathD* parent, const PathD& path) : PolyPath(parent)
		{
			scale_ = parent ? parent->scale_ : 1.0;
			polygon_ = path;
		}

		~PolyPathD() override {
			childs_.resize(0);
		}

		PolyPathD* operator [] (size_t index) const
		{
			return childs_[index].get();
		}

		PolyPathD* Child(size_t index) const
		{
			return childs_[index].get();
		}

		PolyPathDList::const_iterator begin() const { return childs_.cbegin(); }
		PolyPathDList::const_iterator end() const { return childs_.cend(); }

		void SetScale(double value) { scale_ = value; }
		double Scale() const { return scale_; }

		PolyPathD* AddChild(const Path64& path) override
		{
			return childs_.emplace_back(std::make_unique<PolyPathD>(this, path)).get();
		}

		PolyPathD* AddChild(const PathD& path)
		{
			return childs_.emplace_back(std::make_unique<PolyPathD>(this, path)).get();
		}

		void Clear() override
		{
			childs_.resize(0);
		}

		size_t Count() const override
		{
			return childs_.size();
		}

		const PathD& Polygon() const { return polygon_; }

		double Area() const
		{
			return std::accumulate(childs_.begin(), childs_.end(),
				Clipper2Lib::Area<double>(polygon_),
				[](double a, const auto& child) {return a + child->Area(); });
		}
	};

	class Clipper64 : public ClipperBase
	{
	private:
		void BuildPaths64(Paths64& solutionClosed, Paths64* solutionOpen);
		void BuildTree64(PolyPath64& polytree, Paths64& open_paths);
	public:
#ifdef USINGZ
		void SetZCallback(ZCallback64 cb) { zCallback_ = cb; }
#endif

		void AddSubject(const Paths64& subjects)
		{
			AddPaths(subjects, PathType::Subject, false);
		}
		void AddOpenSubject(const Paths64& open_subjects)
		{
			AddPaths(open_subjects, PathType::Subject, true);
		}
		void AddClip(const Paths64& clips)
		{
			AddPaths(clips, PathType::Clip, false);
		}

		bool Execute(ClipType clip_type,
			FillRule fill_rule, Paths64& closed_paths)
		{
			Paths64 dummy;
			return Execute(clip_type, fill_rule, closed_paths, dummy);
		}

		bool Execute(ClipType clip_type, FillRule fill_rule,
			Paths64& closed_paths, Paths64& open_paths)
		{
			CleanUpOnExit clean_up{ *this };
			closed_paths.clear();
			open_paths.clear();

			if (ExecuteInternal(clip_type, fill_rule, false))
					BuildPaths64(closed_paths, &open_paths);

			return succeeded_;
		}

		bool Execute(ClipType clip_type, FillRule fill_rule, PolyTree64& polytree)
		{
			Paths64 dummy;
			return Execute(clip_type, fill_rule, polytree, dummy);
		}

		bool Execute(ClipType clip_type,
			FillRule fill_rule, PolyTree64& polytree, Paths64& open_paths)
		{
			CleanUpOnExit clean_up{ *this };

			if (ExecuteInternal(clip_type, fill_rule, true))
			{
				open_paths.clear();
				polytree.Clear();
				BuildTree64(polytree, open_paths);
			}

			return succeeded_;
		}
	};

	class ClipperD : public ClipperBase {
	private:
		double scale_ = 1.0, invScale_ = 1.0;
#ifdef USINGZ
		ZCallbackD zCallbackD_ = nullptr;
#endif
		void BuildPathsD(PathsD& solutionClosed, PathsD* solutionOpen);
		void BuildTreeD(PolyPathD& polytree, PathsD& open_paths);
	public:
		explicit ClipperD(int precision = 2) : ClipperBase()
		{
			CheckPrecisionRange(precision, error_code_);
			// to optimize scaling / descaling precision
			// set the scale to a power of double's radix (2) (#25)
			scale_ = std::pow(std::numeric_limits<double>::radix,
				std::ilogb(std::pow(10, precision)) + 1);
			invScale_ = 1 / scale_;
		}

#ifdef USINGZ
		void SetZCallback(ZCallbackD cb) { zCallbackD_ = cb; }

		void ZCB(const Point64& e1bot, const Point64& e1top,
			const Point64& e2bot, const Point64& e2top, Point64& pt)
		{
			// de-scale (x & y)
			// temporarily convert integers to their initial float values
			// this will slow clipping marginally but will make it much easier
			// to understand the coordinates passed to the callback function
			PointD tmp = PointD(pt) * invScale_;
			PointD e1b = PointD(e1bot) * invScale_;
			PointD e1t = PointD(e1top) * invScale_;
			PointD e2b = PointD(e2bot) * invScale_;
			PointD e2t = PointD(e2top) * invScale_;
			zCallbackD_(e1b,e1t, e2b, e2t, tmp);
			pt.z = tmp.z; // only update 'z'
		}

		void CheckCallback()
		{
			if(zCallbackD_)
				// if the user defined float point callback has been assigned
				// then assign the proxy callback function
				ClipperBase::zCallback_ =
					std::bind(&ClipperD::ZCB, this, std::placeholders::_1,
					std::placeholders::_2, std::placeholders::_3,
					std::placeholders::_4, std::placeholders::_5);
			else
				ClipperBase::zCallback_ = nullptr;
		}

#endif

		void AddSubject(const PathsD& subjects)
		{
			AddPaths(ScalePaths<int64_t, double>(subjects, scale_, error_code_), PathType::Subject, false);
		}

		void AddOpenSubject(const PathsD& open_subjects)
		{
			AddPaths(ScalePaths<int64_t, double>(open_subjects, scale_, error_code_), PathType::Subject, true);
		}

		void AddClip(const PathsD& clips)
		{
			AddPaths(ScalePaths<int64_t, double>(clips, scale_, error_code_), PathType::Clip, false);
		}

		bool Execute(ClipType clip_type, FillRule fill_rule, PathsD& closed_paths)
		{
			PathsD dummy;
			return Execute(clip_type, fill_rule, closed_paths, dummy);
		}

		bool Execute(ClipType clip_type,
			FillRule fill_rule, PathsD& closed_paths, PathsD& open_paths)
		{
			CleanUpOnExit clean_up{ *this };
#ifdef USINGZ
			CheckCallback();
#endif

			if (ExecuteInternal(clip_type, fill_rule, false))
			{
				BuildPathsD(closed_paths, &open_paths);
			}

			return succeeded_;
		}

		bool Execute(ClipType clip_type, FillRule fill_rule, PolyTreeD& polytree)
		{
			PathsD dummy;
			return Execute(clip_type, fill_rule, polytree, dummy);
		}

		bool Execute(ClipType clip_type,
			FillRule fill_rule, PolyTreeD& polytree, PathsD& open_paths)
		{
			CleanUpOnExit clean_up{ *this };
#ifdef USINGZ
			CheckCallback();
#endif

			if (ExecuteInternal(clip_type, fill_rule, true))
			{
				polytree.Clear();
				polytree.SetScale(invScale_);
				open_paths.clear();
				BuildTreeD(polytree, open_paths);
			}

			return succeeded_;
		}

	};

}  // namespace

#endif  // CLIPPER_ENGINE_H
