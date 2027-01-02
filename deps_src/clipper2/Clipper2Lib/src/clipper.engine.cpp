/*******************************************************************************
* Author    :  Angus Johnson                                                   *
* Date      :  21 February 2026                                                *
* Website   :  https://www.angusj.com                                          *
* Copyright :  Angus Johnson 2010-2026                                         *
* Purpose   :  This is the main polygon clipping module                        *
* License   :  https://www.boost.org/LICENSE_1_0.txt                           *
*******************************************************************************/

#include "clipper2/clipper.engine.h"
#include "clipper2/clipper.h"
#include <algorithm>
#include <cassert>
#include <stdexcept>
#include <cmath>
#include <type_traits>
#include <oneapi/tbb/scalable_allocator.h>

CLIPPER2_NO_FP_CONTRACT

namespace Clipper2Lib {

  static const Rect64 invalid_rect = Rect64(false);

  // Orca: tracked meetings. Active edges from which on tracking them is cheaper than walking them
  static constexpr size_t min_tracked_edges = 32;
  // how many edges are walked in the time it takes to find the next meeting of one
  static constexpr int64_t meeting_cost = 8;
  // for how many scanbeams the sweep walks the edges when tracking them has not paid off, the first time
  static constexpr int64_t first_walked_beams = 1024;

  // Orca: scanline list. Up to this length a sorted insertion is cheaper than merging.
  static constexpr size_t max_insertion_size = 64;

  // Every closed path (ie polygon) is made up of a series of vertices forming edge 
  // 'bounds' that alternate between ascending bounds (containing edges going up 
  // relative to the Y-axis) and descending bounds. 'Local Minima' refers to
  // vertices where ascending and descending bounds join at the bottom, and
  // 'Local Maxima' are where ascending and descending bounds join at the top.

  struct Scanline {
    int64_t y = 0;
    Scanline* next = nullptr;

    explicit Scanline(int64_t y_) : y(y_) {}
  };

  struct HorzSegSorter {
    inline bool operator()(const HorzSegment& hs1, const HorzSegment& hs2)
    {
      if (!hs1.right_op || !hs2.right_op) return (hs1.right_op);
      return  hs2.left_op->pt.x > hs1.left_op->pt.x;
    }
  };

  struct LocMinSorter {
    inline bool operator()(const LocalMinima& locMin1,
      const LocalMinima& locMin2)
    {
      if (locMin2.vertex->pt.y != locMin1.vertex->pt.y)
        return locMin2.vertex->pt.y < locMin1.vertex->pt.y;

      return locMin2.vertex->pt.x > locMin1.vertex->pt.x;
    }
  };


  inline bool IsOdd(int val)
  {
    return (val & 1) ? true : false;
  }


  inline bool IsHotEdge(const Active& e)
  {
    return (e.outrec);
  }


  inline bool IsOpen(const Active& e)
  {
    return (e.local_min->is_open);
  }


  inline bool IsOpenEnd(const Vertex& v)
  {
    return (v.flags & (VertexFlags::OpenStart | VertexFlags::OpenEnd)) !=
      VertexFlags::Empty;
  }


  inline bool IsOpenEnd(const Active& ae)
  {
    return IsOpenEnd(*ae.vertex_top);
  }


  inline Active* GetPrevHotEdge(const Active& e)
  {
    Active* prev = e.prev_in_ael;
    while (prev && (IsOpen(*prev) || !IsHotEdge(*prev)))
      prev = prev->prev_in_ael;
    return prev;
  }

  inline bool IsFront(const Active& e)
  {
    return (&e == e.outrec->front_edge);
  }

  inline bool IsInvalidPath(OutPt* op)
  {
    return (!op || op->next == op);
  }

  /*******************************************************************************
    *  Dx:                             0(90deg)                                    *
    *                                  |                                           *
    *               +inf (180deg) <--- o ---> -inf (0deg)                          *
    *******************************************************************************/

  inline double GetDx(const Point64& pt1, const Point64& pt2)
  {
    double dy = double(pt2.y - pt1.y);
    if (dy != 0)
      return double(pt2.x - pt1.x) / dy;
    else if (pt2.x > pt1.x)
      return -std::numeric_limits<double>::max();
    else
      return std::numeric_limits<double>::max();
  }

  inline int64_t TopX(const Active& ae, const int64_t currentY)
  {
    if ((currentY == ae.top.y) || (ae.top.x == ae.bot.x)) return ae.top.x;
    else if (currentY == ae.bot.y) return ae.bot.x;
    else return ae.bot.x + RoundToInt64(ae.dx * (currentY - ae.bot.y));
    // nb: std::nearbyint (or std::round) substantially *improves* performance here
    // as it greatly improves the likelihood of edge adjacency in ProcessIntersectList().
  }


  inline bool IsHorizontal(const Active& e)
  {
    return (e.top.y == e.bot.y);
  }


  inline bool IsHeadingRightHorz(const Active& e)
  {
    return e.dx == -std::numeric_limits<double>::max();
  }


  inline bool IsHeadingLeftHorz(const Active& e)
  {
    return e.dx == std::numeric_limits<double>::max();
  }


  inline void SwapActives(Active*& e1, Active*& e2)
  {
    Active* e = e1;
    e1 = e2;
    e2 = e;
  }

  inline PathType GetPolyType(const Active& e)
  {
    return e.local_min->polytype;
  }

  inline bool IsSamePolyType(const Active& e1, const Active& e2)
  {
    return e1.local_min->polytype == e2.local_min->polytype;
  }

  inline void SetDx(Active& e)
  {
    e.dx = GetDx(e.bot, e.top);
  }

  inline Vertex* NextVertex(const Active& e)
  {
    if (e.wind_dx > 0)
      return e.vertex_top->next;
    else
      return e.vertex_top->prev;
  }

  //PrevPrevVertex: useful to get the (inverted Y-axis) top of the
  //alternate edge (ie left or right bound) during edge insertion.
  inline Vertex* PrevPrevVertex(const Active& ae)
  {
    if (ae.wind_dx > 0)
      return ae.vertex_top->prev->prev;
    else
      return ae.vertex_top->next->next;
  }


  inline bool IsMaxima(const Vertex& v)
  {
    return ((v.flags & VertexFlags::LocalMax) != VertexFlags::Empty);
  }


  inline bool IsMaxima(const Active& e)
  {
    return IsMaxima(*e.vertex_top);
  }

  inline Vertex* GetCurrYMaximaVertex_Open(const Active& e)
  {
    Vertex* result = e.vertex_top;
    if (e.wind_dx > 0)
      while ((result->next->pt.y == result->pt.y) &&
        ((result->flags & (VertexFlags::OpenEnd |
          VertexFlags::LocalMax)) == VertexFlags::Empty))
            result = result->next;
    else
      while (result->prev->pt.y == result->pt.y &&
        ((result->flags & (VertexFlags::OpenEnd |
          VertexFlags::LocalMax)) == VertexFlags::Empty))
          result = result->prev;
    if (!IsMaxima(*result)) result = nullptr; // not a maxima
    return result;
  }

    inline Vertex* GetCurrYMaximaVertex(const Active& e)
  {
    Vertex* result = e.vertex_top;
    if (e.wind_dx > 0)
      while (result->next->pt.y == result->pt.y) result = result->next;
    else
      while (result->prev->pt.y == result->pt.y) result = result->prev;
    if (!IsMaxima(*result)) result = nullptr; // not a maxima
    return result;
  }

  Active* GetMaximaPair(const Active& e)
  {
    Active* e2;
    e2 = e.next_in_ael;
    while (e2)
    {
      if (e2->vertex_top == e.vertex_top) return e2;  // Found!
      e2 = e2->next_in_ael;
    }
    return nullptr;
  }

  inline size_t PointCount(OutPt* op)
  {
    OutPt* op2 = op;
    size_t cnt = 0;
    do
    {
      op2 = op2->next;
      ++cnt;
    } while (op2 != op);
    return cnt;
  }

  // OutPts belong to the clipper's arena, so disposing of them only unlinks them

  inline OutPt* DisposeOutPt(OutPt* op)
  {
    OutPt* result = op->next;
    op->prev->next = op->next;
    op->next->prev = op->prev;
    return result;
  }


  inline void DisposeOutPts(OutRec* outrec)
  {
    outrec->pts = nullptr;
    outrec->is_disposed = true;
  }


  bool IntersectListSort(const IntersectNode& a, const IntersectNode& b)
  {
    //note different inequality tests ...
    return (a.pt.y == b.pt.y) ? (a.pt.x < b.pt.x) : (a.pt.y > b.pt.y);
  }


  inline void SetSides(OutRec& outrec, Active& start_edge, Active& end_edge)
  {
    outrec.front_edge = &start_edge;
    outrec.back_edge = &end_edge;
  }


  void SwapOutrecs(Active& e1, Active& e2)
  {
    OutRec* or1 = e1.outrec;
    OutRec* or2 = e2.outrec;
    if (or1 == or2)
    {
      Active* e = or1->front_edge;
      or1->front_edge = or1->back_edge;
      or1->back_edge = e;
      return;
    }
    if (or1)
    {
      if (&e1 == or1->front_edge)
        or1->front_edge = &e2;
      else
        or1->back_edge = &e2;
    }
    if (or2)
    {
      if (&e2 == or2->front_edge)
        or2->front_edge = &e1;
      else
        or2->back_edge = &e1;
    }
    e1.outrec = or2;
    e2.outrec = or1;
  }


  double Area(OutPt* op)
  {
    //https://en.wikipedia.org/wiki/Shoelace_formula
    double result = 0.0;
    OutPt* op2 = op;
    do
    {
      result += static_cast<double>(op2->prev->pt.y + op2->pt.y) *
        static_cast<double>(op2->prev->pt.x - op2->pt.x);
      op2 = op2->next;
    } while (op2 != op);
    return result * 0.5;
  }

  inline double AreaTriangle(const Point64& pt1,
    const Point64& pt2, const Point64& pt3)
  {
    return (static_cast<double>(pt3.y + pt1.y) * static_cast<double>(pt3.x - pt1.x) +
      static_cast<double>(pt1.y + pt2.y) * static_cast<double>(pt1.x - pt2.x) +
      static_cast<double>(pt2.y + pt3.y) * static_cast<double>(pt2.x - pt3.x));
  }

  void ReverseOutPts(OutPt* op)
  {
    if (!op) return;

    OutPt* op1 = op;
    OutPt* op2;

    do
    {
      op2 = op1->next;
      op1->next = op1->prev;
      op1->prev = op2;
      op1 = op2;
    } while (op1 != op);
  }

  inline void SwapSides(OutRec& outrec)
  {
    Active* e2 = outrec.front_edge;
    outrec.front_edge = outrec.back_edge;
    outrec.back_edge = e2;
    outrec.pts = outrec.pts->next;
  }

  inline OutRec* GetRealOutRec(OutRec* outrec)
  {
    while (outrec && !outrec->pts) outrec = outrec->owner;
    return outrec;
  }

  inline bool IsValidOwner(OutRec* outrec, OutRec* testOwner)
  {
    // prevent outrec owning itself either directly or indirectly
    while (testOwner && testOwner != outrec) testOwner = testOwner->owner;
    return !testOwner;
  }

  inline void UncoupleOutRec(const Active& ae)
  {
    OutRec* outrec = ae.outrec;
    if (!outrec) return;
    outrec->front_edge->outrec = nullptr;
    outrec->back_edge->outrec = nullptr;
    outrec->front_edge = nullptr;
    outrec->back_edge = nullptr;
  }


  inline bool PtsReallyClose(const Point64& pt1, const Point64& pt2)
  {
    return (std::llabs(pt1.x - pt2.x) < 2) && (std::llabs(pt1.y - pt2.y) < 2);
  }

  inline bool IsVerySmallTriangle(const OutPt& op)
  {
    return op.next->next == op.prev &&
      (PtsReallyClose(op.prev->pt, op.next->pt) ||
        PtsReallyClose(op.pt, op.next->pt) ||
        PtsReallyClose(op.pt, op.prev->pt));
  }

  inline bool IsValidClosedPath(const OutPt* op)
  {
    return op && (op->next != op) && (op->next != op->prev) &&
      !IsVerySmallTriangle(*op);
  }

  inline bool OutrecIsAscending(const Active* hotEdge)
  {
    return (hotEdge == hotEdge->outrec->front_edge);
  }

  inline void SwapFrontBackSides(OutRec& outrec)
  {
    Active* tmp = outrec.front_edge;
    outrec.front_edge = outrec.back_edge;
    outrec.back_edge = tmp;
    outrec.pts = outrec.pts->next;
  }

  inline bool EdgesAdjacentInAEL(const IntersectNode& inode)
  {
    return (inode.edge1->next_in_ael == inode.edge2) || (inode.edge1->prev_in_ael == inode.edge2);
  }

  inline bool IsJoined(const Active& e)
  {
    return e.join_with != JoinWith::NoJoin;
  }

  inline void SetOwner(OutRec* outrec, OutRec* new_owner)
  {
    //precondition1: new_owner is never null
    OutRec* owner = GetRealOutRec(new_owner->owner);

    if (owner != new_owner->owner)
    {
      new_owner->owner = owner;
      new_owner->is_sweep_ring = false;
    }

    OutRec* tmp = new_owner;

    while (tmp && tmp != outrec) tmp = tmp->owner;

    if (tmp)
    {
      new_owner->owner = outrec->owner;
      new_owner->is_sweep_ring = false;
    }

    outrec->owner = new_owner;
  }

  int StripeIndex::YToStripe(int64_t y) const
  {
    const int64_t s = (y - y_min_) / stripe_height_;

    if (s < 0) return 0;
    if (s >= stripe_count_) return stripe_count_ - 1;

    return static_cast<int>(s);
  }

  void StripeIndex::Build(std::vector<StripeEdge>&& edges)
  {
    edges_ = std::move(edges);
    stripes_.clear();

    if (edges_.empty())
    {
      y_min_ = 0;
      stripe_height_ = 1;
      stripe_count_ = 1;
      return;
    }

    y_min_ = edges_[0].a.y;
    int64_t y_max = edges_[0].a.y;

    for (const StripeEdge& e : edges_)
    {
      y_min_ = std::min(y_min_, std::min(e.a.y, e.b.y));
      y_max = std::max(y_max, std::max(e.a.y, e.b.y));
    }

    // Brute force calls every point outside a zero-height ring, even one on the ring,
    // so decline it rather than answer IsOn.
    if (y_max == y_min_)
    {
      edges_.clear();
      return;
    }

    stripe_count_ = static_cast<int>(std::sqrt(static_cast<double>(edges_.size())));
    if (stripe_count_ < 1) stripe_count_ = 1;
    if (stripe_count_ > 65536) stripe_count_ = 65536;

    stripe_height_ = (y_max - y_min_ + stripe_count_ - 1) / stripe_count_;

    // Decline rings whose edges each span many stripes (tall "comb" edges); indexing
    // loses to brute force there. Empty edges_ signals the fallback to callers.
    int64_t total_refs = 0;

    for (const StripeEdge& e : edges_)
      total_refs += YToStripe(std::max(e.a.y, e.b.y)) - YToStripe(std::min(e.a.y, e.b.y)) + 1;

    if (total_refs > static_cast<int64_t>(edges_.size()) * 8)
    {
      edges_.clear();
      return;
    }

    stripes_.resize(stripe_count_);

    for (size_t i = 0; i < edges_.size(); ++i)
    {
      const StripeEdge& e = edges_[i];
      const int s_min = YToStripe(std::min(e.a.y, e.b.y));
      const int s_max = YToStripe(std::max(e.a.y, e.b.y));

      for (int s = s_min; s <= s_max; ++s)
        stripes_[s].push_back(static_cast<int32_t>(i));
    }
  }

  void StripeIndex::BuildFromPath(const Path64& path)
  {
    std::vector<StripeEdge> edges;

    if (path.size() >= 3)
    {
      edges.reserve(path.size());

      for (size_t i = 0, j = path.size() - 1; i < path.size(); j = i++)
        if (path[j].x != path[i].x || path[j].y != path[i].y)
          edges.push_back({ path[j], path[i] });
    }

    Build(std::move(edges));
  }

  void StripeIndex::BuildFromRing(const OutPt* op)
  {
    std::vector<StripeEdge> edges;

    if (op && op->next != op && op->prev != op->next)
    {
      const OutPt* cur = op;

      do
      {
        const OutPt* nxt = cur->next;

        if (cur->pt.x != nxt->pt.x || cur->pt.y != nxt->pt.y)
          edges.push_back({ cur->pt, nxt->pt });

        cur = nxt;
      } while (cur != op);
    }

    Build(std::move(edges));
  }

  PointInPolygonResult StripeIndex::PointInPolygon(const Point64& pt) const
  {
    if (edges_.empty()) return PointInPolygonResult::IsOutside;

    const std::vector<int32_t>& stripe = stripes_[YToStripe(pt.y)];
    bool inside = false;

    for (int32_t idx : stripe)
    {
      const StripeEdge& e = edges_[idx];

      // Skip edges that cannot meet the rightward ray.
      if ((e.a.y < pt.y && e.b.y < pt.y) || (e.a.y > pt.y && e.b.y > pt.y) ||
        (e.a.x < pt.x && e.b.x < pt.x))
        continue;

      const int cross = CrossProductSign(e.a, e.b, pt);

      // The skip above already bounds pt.y and the upper x, so on-segment needs only the lower x.
      if (cross == 0 && pt.x >= std::min(e.a.x, e.b.x))
        return PointInPolygonResult::IsOn;

      // Half-open crossing so horizontal edges never affect parity (IsOn only).
      if ((e.a.y > pt.y) != (e.b.y > pt.y))
      {
        if (e.b.y > pt.y ? cross > 0 : cross < 0)
          inside = !inside;
      }
    }

    return inside ? PointInPolygonResult::IsInside : PointInPolygonResult::IsOutside;
  }

  static PointInPolygonResult PointInOpPolygon(const Point64& pt, OutPt* op)
  {
    if (op == op->next || op->prev == op->next)
      return PointInPolygonResult::IsOutside;

    OutPt* op2 = op;
    do
    {
      if (op->pt.y != pt.y) break;
      op = op->next;
    } while (op != op2);
    if (op->pt.y == pt.y) // not a proper polygon
      return PointInPolygonResult::IsOutside;

    bool is_above = op->pt.y < pt.y, starting_above = is_above;
    int val = 0;
    op2 = op->next;
    while (op2 != op)
    {
      if (is_above)
        while (op2 != op && op2->pt.y < pt.y) op2 = op2->next;
      else
        while (op2 != op && op2->pt.y > pt.y) op2 = op2->next;
      if (op2 == op) break;

      // must have touched or crossed the pt.Y horizontal
      // and this must happen an even number of times

      if (op2->pt.y == pt.y) // touching the horizontal
      {
        if (op2->pt.x == pt.x || (op2->pt.y == op2->prev->pt.y &&
          (pt.x < op2->prev->pt.x) != (pt.x < op2->pt.x)))
          return PointInPolygonResult::IsOn;

        op2 = op2->next;
        if (op2 == op) break;
        continue;
      }

      if (pt.x < op2->pt.x && pt.x < op2->prev->pt.x);
      // do nothing because
      // we're only interested in edges crossing on the left
      else if ((pt.x > op2->prev->pt.x && pt.x > op2->pt.x))
        val = 1 - val; // toggle val
      else
      {
        int i = CrossProductSign(op2->prev->pt, op2->pt, pt);
        if (i == 0) return PointInPolygonResult::IsOn;
        if ((i < 0) == is_above) val = 1 - val;
      }
      is_above = !is_above;
      op2 = op2->next;
    }

    if (is_above != starting_above)
    {
      int i = CrossProductSign(op2->prev->pt, op2->pt, pt);
      if (i == 0) return PointInPolygonResult::IsOn;
      if ((i < 0) == is_above) val = 1 - val;
    }

    if (val == 0) return PointInPolygonResult::IsOutside;
    else return PointInPolygonResult::IsInside;
  }

  inline Path64 GetCleanPath(OutPt* op)
  {
    Path64 result;
    OutPt* op2 = op;
    while (op2->next != op &&
      ((op2->pt.x == op2->next->pt.x && op2->pt.x == op2->prev->pt.x) ||
        (op2->pt.y == op2->next->pt.y && op2->pt.y == op2->prev->pt.y))) op2 = op2->next;
    result.emplace_back(op2->pt);
    OutPt* prevOp = op2;
    op2 = op2->next;
    while (op2 != op)
    {
      if ((op2->pt.x != op2->next->pt.x || op2->pt.x != prevOp->pt.x) &&
        (op2->pt.y != op2->next->pt.y || op2->pt.y != prevOp->pt.y))
      {
        result.emplace_back(op2->pt);
        prevOp = op2;
      }
      op2 = op2->next;
    }
    return result;
  }

  inline bool Path2ContainsPath1(OutPt* op1, OutPt* op2)
  {
    // this function accommodates rounding errors that 
    // can cause path micro intersections
    PointInPolygonResult pip = PointInPolygonResult::IsOn;
    OutPt* op = op1;
    do {
      switch (PointInOpPolygon(op->pt, op2))
      {
      case PointInPolygonResult::IsOutside:
        if (pip == PointInPolygonResult::IsOutside) return false;
        pip = PointInPolygonResult::IsOutside;
        break;
      case PointInPolygonResult::IsInside:
        if (pip == PointInPolygonResult::IsInside) return true;
        pip = PointInPolygonResult::IsInside;
        break;
      default: break;
      }
      op = op->next;
    } while (op != op1);
    // result unclear, so try again using cleaned paths
    return Path2ContainsPath1(GetCleanPath(op1), GetCleanPath(op2)); // (#973)
  }

  // Path2ContainsPath1 variant using a StripeIndex cached on the owner. Small owners
  // and the ambiguity fallback defer to the brute-force overload, so results match.
  static bool Path2ContainsPath1Indexed(OutPt* op1, OutRec* owner, size_t index_threshold)
  {
    if (owner->path.size() <= index_threshold)
      return Path2ContainsPath1(op1, owner->pts);

    if (!owner->pip_index)
    {
      // Build into a local first so a throw cannot cache a partial index.
      auto index = std::make_unique<StripeIndex>();
      index->BuildFromRing(owner->pts);
      owner->pip_index = std::move(index);
    }

    // Empty means the index declined this ring (see StripeIndex::Build).
    if (owner->pip_index->Empty())
      return Path2ContainsPath1(op1, owner->pts);

    PointInPolygonResult pip = PointInPolygonResult::IsOn;
    OutPt* op = op1;

    do
    {
      switch (owner->pip_index->PointInPolygon(op->pt))
      {
      case PointInPolygonResult::IsOutside:
        if (pip == PointInPolygonResult::IsOutside) return false;
        pip = PointInPolygonResult::IsOutside;
        break;
      case PointInPolygonResult::IsInside:
        if (pip == PointInPolygonResult::IsInside) return true;
        pip = PointInPolygonResult::IsInside;
        break;
      default: break;
      }

      op = op->next;
    } while (op != op1);

    // ambiguous, defer to the exact cleaned-path test
    return Path2ContainsPath1(GetCleanPath(op1), GetCleanPath(owner->pts)); // (#973)
  }

  void AddLocMin(LocalMinimaList& list,
    Vertex& vert, PathType polytype, bool is_open)
  {
    //make sure the vertex is added only once ...
    if ((VertexFlags::LocalMin & vert.flags) != VertexFlags::Empty) return;

    vert.flags = (vert.flags | VertexFlags::LocalMin);
    list.emplace_back(&vert, polytype, is_open);
  }

  void AddPaths_(const Paths64& paths, PathType polytype, bool is_open,
    Vector<VertexList>& vertexLists, LocalMinimaList& locMinList)
  {
    const auto total_vertex_count =
      std::accumulate(paths.begin(), paths.end(), size_t(0),
        [](const auto& a, const Path64& path)
        {return a + path.size(); });
    if (total_vertex_count == 0) return;

    // Orca: scalable allocator. The vertices point to each other, so the list mustn't grow past what it reserves
    VertexList& vertices = vertexLists.emplace_back();
    vertices.reserve(total_vertex_count);
    for (const Path64& path : paths)
    {
      //for each path create a circular double linked list of vertices
      Vertex* v0 = nullptr, * curr_v = nullptr, * prev_v = nullptr;

      int cnt = 0;
      for (const Point64& pt : path)
      {
        if (prev_v && prev_v->pt == pt) continue; // ie skips duplicates
        vertices.push_back(Vertex{ pt, nullptr, prev_v, VertexFlags::Empty });
        curr_v = &vertices.back();
        if (prev_v) prev_v->next = curr_v;
        else v0 = curr_v;
        prev_v = curr_v;
        cnt++;
      }
      if (!prev_v || !prev_v->prev) continue;
      if (!is_open && prev_v->pt == v0->pt)
        prev_v = prev_v->prev;
      prev_v->next = v0;
      v0->prev = prev_v;
      if (cnt < 2 || (cnt == 2 && !is_open)) continue;

      //now find and assign local minima
      bool going_up, going_up0;
      if (is_open)
      {
        curr_v = v0->next;
        while (curr_v != v0 && curr_v->pt.y == v0->pt.y)
          curr_v = curr_v->next;
        going_up = curr_v->pt.y <= v0->pt.y;
        if (going_up)
        {
          v0->flags = VertexFlags::OpenStart;
          AddLocMin(locMinList , *v0, polytype, true);
        }
        else
          v0->flags = VertexFlags::OpenStart | VertexFlags::LocalMax;
      }
      else // closed path
      {
        prev_v = v0->prev;
        while (prev_v != v0 && prev_v->pt.y == v0->pt.y)
          prev_v = prev_v->prev;
        if (prev_v == v0)
          continue; // only open paths can be completely flat
        going_up = prev_v->pt.y > v0->pt.y;
      }

      going_up0 = going_up;
      prev_v = v0;
      curr_v = v0->next;
      while (curr_v != v0)
      {
        if (curr_v->pt.y > prev_v->pt.y && going_up)
        {
          prev_v->flags = (prev_v->flags | VertexFlags::LocalMax);
          going_up = false;
        }
        else if (curr_v->pt.y < prev_v->pt.y && !going_up)
        {
          going_up = true;
          AddLocMin(locMinList, *prev_v, polytype, is_open);
        }
        prev_v = curr_v;
        curr_v = curr_v->next;
      }

      if (is_open)
      {
        prev_v->flags = prev_v->flags | VertexFlags::OpenEnd;
        if (going_up)
          prev_v->flags = prev_v->flags | VertexFlags::LocalMax;
        else
          AddLocMin(locMinList, *prev_v, polytype, is_open);
      }
      else if (going_up != going_up0)
      {
        if (going_up0) AddLocMin(locMinList, *prev_v, polytype, false);
        else prev_v->flags = prev_v->flags | VertexFlags::LocalMax;
      }
    } // end processing current path
  }

  //------------------------------------------------------------------------------
  // ReuseableDataContainer64 methods ...
  //------------------------------------------------------------------------------

  void ReuseableDataContainer64::AddPaths(const Paths64& paths,
    PathType polytype, bool is_open)
  {
    AddPaths_(paths, polytype, is_open, vertex_lists_, minima_list_);
  }

  ReuseableDataContainer64::~ReuseableDataContainer64()
  {
    Clear();
  }

  void ReuseableDataContainer64::Clear()
  {
    minima_list_.clear();
    vertex_lists_.clear();
  }

  //------------------------------------------------------------------------------
  // Arena methods ...
  //------------------------------------------------------------------------------

  // Tiny operations are fastest with a small first chunk. Chunks then double up
  // to a limit that keeps them below the size at which malloc implementations
  // typically map pages directly.
  constexpr size_t first_arena_chunk_size = 512;
  constexpr size_t max_arena_chunk_size = 64 * 1024;

  void Arena::AddChunk(size_t min_free_size)
  {
    // the header is padded so payloads have the same alignment as operator new
    constexpr size_t header_size =
      (sizeof(Chunk) + alignof(std::max_align_t) - 1) & ~(alignof(std::max_align_t) - 1);
    size_t chunk_size = chunks_ ?
      std::min(2 * chunks_->size, max_arena_chunk_size) : first_arena_chunk_size;
    chunk_size = std::max(chunk_size, header_size + min_free_size);
    char* mem = tbb::scalable_allocator<char>().allocate(chunk_size); // Orca: scalable allocator
    chunks_ = new (mem) Chunk{ chunks_, chunk_size };
    front_ = mem + header_size;
    back_ = mem + chunk_size;
  }

  void Arena::Release()
  {
    while (chunks_)
    {
      Chunk* prev = chunks_->prev;
      // Orca: scalable allocator, as in AddChunk()
      tbb::scalable_allocator<char>().deallocate(reinterpret_cast<char*>(chunks_), chunks_->size);
      chunks_ = prev;
    }

    front_ = nullptr;
    back_ = nullptr;
  }

  //------------------------------------------------------------------------------
  // ClipperBase methods ...
  //------------------------------------------------------------------------------

  // the arena doesn't run destructors, DisposeAllOutRecs destroys the OutRecs itself
  static_assert(std::is_trivially_destructible<OutPt>::value &&
    std::is_trivially_destructible<Active>::value, "arena objects must be trivially destructible");

  ClipperBase::~ClipperBase()
  {
    Clear();
  }

  void ClipperBase::CleanUp()
  {
    actives_ = nullptr;
    free_actives_ = nullptr;
    // nothing here may allocate, as it runs too when memory runs out during a sweep
    // Orca: tracked meetings
    ResetTracking();
    edge_tops_ = EdgeEventQueue();
    active_count_ = 0;
    scanline_list_.clear();
    new_scanlines_.clear();
    intersect_nodes_.clear();
    sel_order_.clear();
    DisposeAllOutRecs();
    horz_seg_list_.clear();
    horz_join_list_.clear();
#ifdef USINGZ
    collect_crossing_ops_ = false;
    crossing_ops_.clear();
#endif
    arena_.Release();
    sweep_bands_.clear();
    // Orca: edge runs, they point to vertices and to the ring points released above
    input_runs_.clear();
    output_runs_.clear();
    ring_runs_.clear();
    is_input_in_range_ = true;
  }


  void ClipperBase::Clear()
  {
    CleanUp();
    DisposeVerticesAndLocalMinima();
    SetLocalMinima(minima_list_.begin());
    minima_list_sorted_ = false;
    has_open_paths_ = false;
  }


  void ClipperBase::Reset()
  {
    if (!minima_list_sorted_)
    {
      std::stable_sort(minima_list_.begin(), minima_list_.end(), LocMinSorter()); //#594
      minima_list_sorted_ = true;
    }
    // the local minima aren't added to scanline_list_ since they're already
    // sorted, instead PopScanline() merges them with scanline_list_
    SetLocalMinima(minima_list_.begin());
    actives_ = nullptr;
    sel_ = nullptr;
    // Orca: tracked meetings
    tracking_loss_ = 0;
    edges_to_walk_ = 0;
    beams_to_walk_ = first_walked_beams;
    succeeded_ = true;
  }


#ifdef USINGZ
  void ClipperBase::SetZ(const Active& e1, const Active& e2, Point64& ip)
  {
    if (!zCallback_) return;

    for (OutPt*& op : crossing_ops_)
    {
      if (op && &op->pt == &ip) op = nullptr;
    }

    // prioritize subject over clip vertices by passing
    // subject vertices before clip vertices in the callback
    if (GetPolyType(e1) == PathType::Subject)
    {
      if (ip == e1.bot) ip.z = e1.bot.z;
      else if (ip == e1.top) ip.z = e1.top.z;
      else if (ip == e2.bot) ip.z = e2.bot.z;
      else if (ip == e2.top) ip.z = e2.top.z;
      else ip.z = DefaultZ;
      zCallback_(e1.bot, e1.top, e2.bot, e2.top, ip);
    }
    else
    {
      if (ip == e2.bot) ip.z = e2.bot.z;
      else if (ip == e2.top) ip.z = e2.top.z;
      else if (ip == e1.bot) ip.z = e1.bot.z;
      else if (ip == e1.top) ip.z = e1.top.z;
      else ip.z = DefaultZ;
      zCallback_(e2.bot, e2.top, e1.bot, e1.top, ip);
    }
  }

  void ClipperBase::SetCrossingZ(const Active& e1, const Active& e2)
  {
    collect_crossing_ops_ = false;
    // IntersectEdges passes the open edge first
    const Active& first = IsOpen(e2) ? e2 : e1;
    const Active& second = IsOpen(e2) ? e1 : e2;

    for (OutPt* op : crossing_ops_)
    {
      if (op) SetZ(first, second, op->pt);
    }

    crossing_ops_.clear();
  }
#endif

  void ClipperBase::AddPath(const Path64& path, PathType polytype, bool is_open)
  {
    AddPaths(Paths64(1, path), polytype, is_open);
  }

  void ClipperBase::AddPaths(const Paths64& paths, PathType polytype, bool is_open)
  {
    if (is_open) has_open_paths_ = true;
    minima_list_sorted_ = false;
    AddPaths_(paths, polytype, is_open, vertex_lists_, minima_list_);
  }

  void ClipperBase::AddReuseableData(const ReuseableDataContainer64& reuseable_data)
  {
    // nb: reuseable_data will continue to own the vertices
    // and remains responsible for their clean up.
    succeeded_ = false;
    minima_list_sorted_ = false;

    for (const LocalMinima& lm : reuseable_data.minima_list_)
    {
      minima_list_.push_back(lm);
      has_open_paths_ = has_open_paths_ || lm.is_open;
    }
  }

  // Orca: scanline list. Adds the top of a new or continued edge to the sorted scanline_list_. When the list is long,
  // PopScanline() merges in all the tops added at one scanline together.
  inline void ClipperBase::InsertScanline(Active& e)
  {
    if (is_tracking_)
    {
      InsertEdgeTop(e);
      return;
    }

    const int64_t y = e.top.y;
    size_t i = scanline_list_.size();
    if (i >= max_insertion_size)
    {
      new_scanlines_.push_back(y);
      return;
    }
    scanline_list_.push_back(y);
    int64_t* list = scanline_list_.data();
    for (; i > 0 && list[i - 1] > y; --i) list[i] = list[i - 1];
    list[i] = y;
  }


  // Orca: tracked meetings, from here to ResetTracking()
  void ClipperBase::InsertEdgeTop(Active& e)
  {
    edge_tops_.push({ e.top.y, &e });
    MarkChanged(e.prev_in_ael);
    MarkChanged(&e);
  }


  int64_t ClipperBase::TrackedX(const Active& e) const
  {
    return IsHorizontal(e) ? e.curr_x : TopX(e, scan_y_);
  }


  // e's position at the current scanline
  inline int64_t ClipperBase::CurrX(const Active& e) const
  {
    return is_tracking_ ? TrackedX(e) : e.curr_x;
  }


  // to call when e, its position in the AEL or its next edge changes
  inline void ClipperBase::MarkChanged(Active* e)
  {
    if (is_tracking_ && e && !e->is_changed) AddChangedEdge(*e);
  }


  void ClipperBase::AddChangedEdge(Active& e)
  {
    e.is_changed = true;
    changed_edges_.push_back(&e);
  }


  // The first y the sweep reaches after y, so the largest one less than y, at which e and next,
  // neighbours in the AEL, may be out of order once both positions are rounded, or the lowest int64_t if there is none.
  // It may be too early, never too late.
  static int64_t GetMeetingY(const Active& e, const Active& next, int64_t y)
  {
    constexpr int64_t never = std::numeric_limits<int64_t>::min();
    // Rounded positions are out of order only if the lines are less than this apart: it covers the error of
    // TopX() and of the distances below.
    constexpr double margin = 1.0 / 128;
    constexpr double max_x = double(int64_t(1) << 40);
    const int64_t end_y = std::max(e.top.y, next.top.y);
    if (end_y >= y) return y - 1;

    const double bot_gap = double(next.bot.x - e.bot.x);
    const double end_x1 = e.dx * double(end_y - e.bot.y);
    const double end_x2 = next.dx * double(end_y - next.bot.y);
    if (std::fabs(bot_gap) + std::fabs(end_x1) + std::fabs(end_x2) > max_x) return y - 1;
    if (e.dx == next.dx && (e.bot == next.bot || (e.dx == 0 && e.bot.x <= next.bot.x))) return never;

    const double gap = bot_gap + (next.dx * double(y - 1 - next.bot.y) - e.dx * double(y - 1 - e.bot.y));
    if (!(gap > margin)) return y - 1;
    const double end_gap = bot_gap + (end_x2 - end_x1);
    if (end_gap > margin) return never;
    // the distance lost with each unit upwards
    const double closing = next.dx - e.dx;
    // in order at end_y itself and far enough apart one unit before it: mostly edges that share their top
    if (end_gap + closing > margin && TopX(e, end_y) <= TopX(next, end_y)) return never;
    if (!(closing > 0)) return y - 1;
    const double steps = std::floor((gap - margin) / closing);
    return steps < double(y - 1 - end_y) ? y - 1 - int64_t(steps) : end_y;
  }


  void ClipperBase::SetMeeting(Active& e, int64_t y)
  {
    e.meet_y = e.next_in_ael ? GetMeetingY(e, *e.next_in_ael, y) : std::numeric_limits<int64_t>::min();
    if (e.meet_y != std::numeric_limits<int64_t>::min()) meetings_.push({ e.meet_y, &e });
  }


  void ClipperBase::StartTracking(const int64_t top_y)
  {
    is_tracking_ = true;
    scanline_list_.clear();

    // the scanline popped last is top_y, and its edges are still there
    for (Active* e = actives_; e; e = e->next_in_ael)
    {
      MarkChanged(e);
      if (e->top.y == top_y)
        ending_edges_.push_back(e);
      else
        InsertScanline(*e);
    }
  }


  void ClipperBase::StopTracking()
  {
    for (Active* e = actives_; e; e = e->next_in_ael)
    {
      e->is_changed = false;
      e->meet_y = std::numeric_limits<int64_t>::min();
    }

    for (; !edge_tops_.empty(); edge_tops_.pop()) scanline_list_.push_back(edge_tops_.top().y);
    std::reverse(scanline_list_.begin(), scanline_list_.end());
    ResetTracking();
  }


  void ClipperBase::ResetTracking()
  {
    is_tracking_ = false;
    changed_edges_.clear();
    crossed_edges_.clear();
    ending_edges_.clear();
    meetings_ = EdgeEventQueue();
  }


  // Orca: scanline list, keeps the y of the next local minima too
  void ClipperBase::SetLocalMinima(LocalMinimaList::iterator iter)
  {
    current_locmin_iter_ = iter;
    has_locmin_ = iter != minima_list_.end();

    if (has_locmin_) locmin_y_ = iter->vertex->pt.y;
  }


  // Orca: scanline list
  void ClipperBase::MergeNewScanlines()
  {
    std::sort(new_scanlines_.begin(), new_scanlines_.end());
    size_t i = scanline_list_.size(), k = new_scanlines_.size();
    scanline_list_.resize(i + k);

    // from the end on, where the next scanlines are, as far as new ones are left
    while (k > 0)
    {
      const bool is_new = i == 0 || scanline_list_[i - 1] <= new_scanlines_[k - 1];
      scanline_list_[i + k - 1] = is_new ? new_scanlines_[k - 1] : scanline_list_[i - 1];
      --(is_new ? k : i);
    }

    new_scanlines_.clear();
  }

  // Orca: tracked meetings, PopScanline() while there are any
  bool ClipperBase::PopEdgeTops(int64_t& y)
  {
    if (!has_locmin_ && edge_tops_.empty()) return false;
    y = has_locmin_ ? locmin_y_ : edge_tops_.top().y;
    if (!edge_tops_.empty() && edge_tops_.top().y > y) y = edge_tops_.top().y;

    for (ending_edges_.clear(); !edge_tops_.empty() && edge_tops_.top().y == y; edge_tops_.pop())
      ending_edges_.push_back(edge_tops_.top().edge);

    return true;
  }


  bool ClipperBase::PopScanline(int64_t& y)
  {
    if (is_tracking_) return PopEdgeTops(y);  // Orca: tracked meetings

    // Orca: scanline list
    if (!new_scanlines_.empty()) MergeNewScanlines();

    // the next scanline is the larger of the next local minima's y (local
    // minima are sorted by descending y) and the last of scanline_list_

    if (!has_locmin_ && scanline_list_.empty()) return false;

    y = has_locmin_ ? locmin_y_ : scanline_list_.back();

    if (!scanline_list_.empty() && scanline_list_.back() > y) y = scanline_list_.back();

    while (!scanline_list_.empty() && y == scanline_list_.back())
      scanline_list_.pop_back();  // Pop duplicates.

    return true;
  }


  bool ClipperBase::PopLocalMinima(int64_t y, LocalMinima*& local_minima)
  {
    if (!has_locmin_ || locmin_y_ != y) return false;

    local_minima = &*current_locmin_iter_;
    SetLocalMinima(current_locmin_iter_ + 1);
    return true;
  }

  void ClipperBase::DisposeAllOutRecs()
  {
    for (auto outrec : outrec_list_) outrec->~OutRec();

    outrec_list_.resize(0);
  }

  void ClipperBase::DisposeVerticesAndLocalMinima()
  {
    minima_list_.clear();
    vertex_lists_.clear();
  }

  bool ClipperBase::IsContributingClosed(const Active& e) const
  {
    switch (fillrule_)
    {
    case FillRule::EvenOdd:
      break;
    case FillRule::NonZero:
      if (abs(e.wind_cnt) != 1) return false;
      break;
    case FillRule::Positive:
      if (e.wind_cnt != 1) return false;
      break;
    case FillRule::Negative:
      if (e.wind_cnt != -1) return false;
      break;
    // Should never happen, but adding this to stop a compiler warning
    default:
      break;
    }

    switch (cliptype_)
    {
    case ClipType::NoClip:
      return false;
    case ClipType::Intersection:
      switch (fillrule_)
      {
      case FillRule::Positive:
        return (e.wind_cnt2 > 0);
      case FillRule::Negative:
        return (e.wind_cnt2 < 0);
      default:
        return (e.wind_cnt2 != 0);
      }
      break;

    case ClipType::Union:
      switch (fillrule_)
      {
      case FillRule::Positive:
        return (e.wind_cnt2 <= 0);
      case FillRule::Negative:
        return (e.wind_cnt2 >= 0);
      default:
        return (e.wind_cnt2 == 0);
      }
      break;

    case ClipType::Difference:
      bool result;
      switch (fillrule_)
      {
      case FillRule::Positive:
        result = (e.wind_cnt2 <= 0);
        break;
      case FillRule::Negative:
        result = (e.wind_cnt2 >= 0);
        break;
      default:
        result = (e.wind_cnt2 == 0);
      }
      if (GetPolyType(e) == PathType::Subject)
        return result;
      else
        return !result;
      break;

    case ClipType::Xor: return true;  break;
    // Should never happen, but adding this to stop a compiler warning
    default:
      break;
    }
    return false;  // we should never get here
  }


  inline bool ClipperBase::IsContributingOpen(const Active& e) const
  {
    bool is_in_clip, is_in_subj;
    switch (fillrule_)
    {
    case FillRule::Positive:
      is_in_clip = e.wind_cnt2 > 0;
      is_in_subj = e.wind_cnt > 0;
      break;
    case FillRule::Negative:
      is_in_clip = e.wind_cnt2 < 0;
      is_in_subj = e.wind_cnt < 0;
      break;
    default:
      is_in_clip = e.wind_cnt2 != 0;
      is_in_subj = e.wind_cnt != 0;
    }

    switch (cliptype_)
    {
    case ClipType::Intersection: return is_in_clip;
    case ClipType::Union: return (!is_in_subj && !is_in_clip);
    default: return !is_in_clip;
    }
  }


  void ClipperBase::SetWindCountForClosedPathEdge(Active& e)
  {
    //Wind counts refer to polygon regions not edges, so here an edge's WindCnt
    //indicates the higher of the wind counts for the two regions touching the
    //edge. (NB Adjacent regions can only ever have their wind counts differ by
    //one. Also, open paths have no meaningful wind directions or counts.)

    Active* e2 = e.prev_in_ael;
    //find the nearest closed path edge of the same PolyType in AEL (heading left)
    PathType pt = GetPolyType(e);
    while (e2 && (GetPolyType(*e2) != pt || IsOpen(*e2))) e2 = e2->prev_in_ael;

    if (!e2)
    {
      e.wind_cnt = e.wind_dx;
      e2 = actives_;
    }
    else if (fillrule_ == FillRule::EvenOdd)
    {
      e.wind_cnt = e.wind_dx;
      e.wind_cnt2 = e2->wind_cnt2;
      e2 = e2->next_in_ael;
    }
    else
    {
      //NonZero, positive, or negative filling here ...
      //if e's WindCnt is in the SAME direction as its WindDx, then polygon
      //filling will be on the right of 'e'.
      //NB neither e2.WindCnt nor e2.WindDx should ever be 0.
      if (e2->wind_cnt * e2->wind_dx < 0)
      {
        //opposite directions so 'e' is outside 'e2' ...
        if (abs(e2->wind_cnt) > 1)
        {
          //outside prev poly but still inside another.
          if (e2->wind_dx * e.wind_dx < 0)
            //reversing direction so use the same WC
            e.wind_cnt = e2->wind_cnt;
          else
            //otherwise keep 'reducing' the WC by 1 (ie towards 0) ...
            e.wind_cnt = e2->wind_cnt + e.wind_dx;
        }
        else
          //now outside all polys of same polytype so set own WC ...
          e.wind_cnt = (IsOpen(e) ? 1 : e.wind_dx);
      }
      else
      {
        //'e' must be inside 'e2'
        if (e2->wind_dx * e.wind_dx < 0)
          //reversing direction so use the same WC
          e.wind_cnt = e2->wind_cnt;
        else
          //otherwise keep 'increasing' the WC by 1 (ie away from 0) ...
          e.wind_cnt = e2->wind_cnt + e.wind_dx;
      }
      e.wind_cnt2 = e2->wind_cnt2;
      e2 = e2->next_in_ael;  // ie get ready to calc WindCnt2
    }

    //update wind_cnt2 ...
    if (fillrule_ == FillRule::EvenOdd)
      while (e2 != &e)
      {
        if (GetPolyType(*e2) != pt && !IsOpen(*e2))
          e.wind_cnt2 = (e.wind_cnt2 == 0 ? 1 : 0);
        e2 = e2->next_in_ael;
      }
    else
      while (e2 != &e)
      {
        if (GetPolyType(*e2) != pt && !IsOpen(*e2))
          e.wind_cnt2 += e2->wind_dx;
        e2 = e2->next_in_ael;
      }
  }


  void ClipperBase::SetWindCountForOpenPathEdge(Active& e)
  {
    Active* e2 = actives_;
    if (fillrule_ == FillRule::EvenOdd)
    {
      int cnt1 = 0, cnt2 = 0;
      while (e2 != &e)
      {
        if (GetPolyType(*e2) == PathType::Clip)
          cnt2++;
        else if (!IsOpen(*e2))
          cnt1++;
        e2 = e2->next_in_ael;
      }
      e.wind_cnt = (IsOdd(cnt1) ? 1 : 0);
      e.wind_cnt2 = (IsOdd(cnt2) ? 1 : 0);
    }
    else
    {
      while (e2 != &e)
      {
        if (GetPolyType(*e2) == PathType::Clip)
          e.wind_cnt2 += e2->wind_dx;
        else if (!IsOpen(*e2))
          e.wind_cnt += e2->wind_dx;
        e2 = e2->next_in_ael;
      }
    }
  }

  inline bool ClipperBase::IsValidAelOrder(const Active& resident, const Active& newcomer) const
  {
    // the newcomer starts at the current scanline
    const int64_t resident_x = CurrX(resident);  // Orca: tracked meetings
    if (newcomer.curr_x != resident_x)
        return newcomer.curr_x > resident_x;

    //get the turning direction  a1.top, a2.bot, a2.top
    int i = CrossProductSign(resident.top, newcomer.bot, newcomer.top);
    if (i != 0) return i < 0;

    //edges must be collinear to get here
    //for starting open paths, place them according to
    //the direction they're about to turn
    if (!IsMaxima(resident) && (resident.top.y > newcomer.top.y))
    {
      return (CrossProductSign(newcomer.bot, resident.top, NextVertex(resident)->pt) <= 0);
    }
    else if (!IsMaxima(newcomer) && (newcomer.top.y > resident.top.y))
    {
      return (CrossProductSign(newcomer.bot, newcomer.top, NextVertex(newcomer)->pt) >= 0);
    }

    int64_t y = newcomer.bot.y;
    bool newcomerIsLeft = newcomer.is_left_bound;

    if (resident.bot.y != y || resident.local_min->vertex->pt.y != y)
      return newcomer.is_left_bound;
    //resident must also have just been inserted
    else if (resident.is_left_bound != newcomerIsLeft)
      return newcomerIsLeft;
    else if (IsCollinear(PrevPrevVertex(resident)->pt,
      resident.bot, resident.top)) return true;
    else
      //compare turning direction of the alternate bound
      return (CrossProductSign(PrevPrevVertex(resident)->pt,
        newcomer.bot, PrevPrevVertex(newcomer)->pt) > 0) == newcomerIsLeft;
  }


  // finger is the left bound inserted just before e at the same y. The scan resumes there
  // when it and its predecessor lie strictly left of e, since only a skipped join partner
  // can precede the finger with a larger curr_x.
  void ClipperBase::InsertLeftEdge(Active& e, Active* finger)
  {
    Active* e2;
    if (!actives_)
    {
      e.prev_in_ael = nullptr;
      e.next_in_ael = nullptr;
      actives_ = &e;
    }
    else if (!IsValidAelOrder(*actives_, e))
    {
      e.prev_in_ael = nullptr;
      e.next_in_ael = actives_;
      actives_->prev_in_ael = &e;
      actives_ = &e;
    }
    else
    {
      e2 = actives_;

      if (finger && CurrX(*finger) < e.curr_x &&
        (!finger->prev_in_ael || CurrX(*finger->prev_in_ael) < e.curr_x))  // Orca: tracked meetings
        e2 = finger;

      while (e2->next_in_ael && IsValidAelOrder(*e2->next_in_ael, e))
        e2 = e2->next_in_ael;
      if (e2->join_with == JoinWith::Right)
        e2 = e2->next_in_ael;
      if (!e2) return; // should never happen and stops compiler warning :)
      e.next_in_ael = e2->next_in_ael;
      if (e2->next_in_ael) e2->next_in_ael->prev_in_ael = &e;
      e.prev_in_ael = e2;
      e2->next_in_ael = &e;
    }

    ++active_count_;
    MarkChanged(e.prev_in_ael);  // Orca: tracked meetings
    MarkChanged(&e);
  }


  inline void ClipperBase::InsertRightEdge(Active& e, Active& e2)
  {
    ++active_count_;
    MarkChanged(&e);  // Orca: tracked meetings
    MarkChanged(&e2);
    e2.next_in_ael = e.next_in_ael;
    if (e.next_in_ael) e.next_in_ael->prev_in_ael = &e2;
    e2.prev_in_ael = &e;
    e.next_in_ael = &e2;
  }


  inline Active* ClipperBase::NewActive()
  {
    if (!free_actives_) return arena_.New<Active, 64>();

    Active* result = free_actives_;
    free_actives_ = result->jump;
    *result = Active();
    return result;
  }


  void ClipperBase::InsertLocalMinimaIntoAEL(int64_t bot_y)
  {
    LocalMinima* local_minima;
    Active* left_bound, * right_bound;
    Active* finger = nullptr;
    //Add any local minima (if any) at BotY ...
    //nb: horizontal local minima edges should contain locMin.vertex.prev

    while (PopLocalMinima(bot_y, local_minima))
    {
      if ((local_minima->vertex->flags & VertexFlags::OpenStart) != VertexFlags::Empty)
      {
        left_bound = nullptr;
      }
      else
      {
        left_bound = NewActive();
        left_bound->bot = local_minima->vertex->pt;
        left_bound->curr_x = left_bound->bot.x;
        left_bound->wind_dx = -1;
        left_bound->vertex_top = local_minima->vertex->prev;  // ie descending
        left_bound->top = left_bound->vertex_top->pt;
        left_bound->local_min = local_minima;
        SetDx(*left_bound);
      }

      if ((local_minima->vertex->flags & VertexFlags::OpenEnd) != VertexFlags::Empty)
      {
        right_bound = nullptr;
      }
      else
      {
        right_bound = NewActive();
        right_bound->bot = local_minima->vertex->pt;
        right_bound->curr_x = right_bound->bot.x;
        right_bound->wind_dx = 1;
        right_bound->vertex_top = local_minima->vertex->next;  // ie ascending
        right_bound->top = right_bound->vertex_top->pt;
        right_bound->local_min = local_minima;
        SetDx(*right_bound);
      }

      //Currently LeftB is just the descending bound and RightB is the ascending.
      //Now if the LeftB isn't on the left of RightB then we need swap them.
      if (left_bound && right_bound)
      {
        if (IsHorizontal(*left_bound))
        {
          if (IsHeadingRightHorz(*left_bound)) SwapActives(left_bound, right_bound);
        }
        else if (IsHorizontal(*right_bound))
        {
          if (IsHeadingLeftHorz(*right_bound)) SwapActives(left_bound, right_bound);
        }
        else if (left_bound->dx < right_bound->dx)
          SwapActives(left_bound, right_bound);
      }
      else if (!left_bound)
      {
        left_bound = right_bound;
        right_bound = nullptr;
      }

      bool contributing;
      left_bound->is_left_bound = true;
      InsertLeftEdge(*left_bound, finger);
      finger = left_bound;

      if (IsOpen(*left_bound))
      {
        SetWindCountForOpenPathEdge(*left_bound);
        contributing = IsContributingOpen(*left_bound);
      }
      else
      {
        SetWindCountForClosedPathEdge(*left_bound);
        contributing = IsContributingClosed(*left_bound);
      }

      if (right_bound)
      {
        right_bound->is_left_bound = false;
        right_bound->wind_cnt = left_bound->wind_cnt;
        right_bound->wind_cnt2 = left_bound->wind_cnt2;
        InsertRightEdge(*left_bound, *right_bound);  ///////
        if (contributing)
        {
          AddLocalMinPoly(*left_bound, *right_bound, left_bound->bot, true);
          if (!IsHorizontal(*left_bound))
            CheckJoinLeft(*left_bound, left_bound->bot);
        }

        while (right_bound->next_in_ael &&
          IsValidAelOrder(*right_bound->next_in_ael, *right_bound))
        {
          IntersectEdges(*right_bound, *right_bound->next_in_ael, right_bound->bot);
          SwapPositionsInAEL(*right_bound, *right_bound->next_in_ael);
        }

        if (IsHorizontal(*right_bound))
          PushHorz(*right_bound);
        else
        {
          CheckJoinRight(*right_bound, right_bound->bot);
          InsertScanline(*right_bound);
        }
      }
      else if (contributing)
      {
        StartOpenPath(*left_bound, left_bound->bot);
      }

      if (IsHorizontal(*left_bound))
        PushHorz(*left_bound);
      else
        InsertScanline(*left_bound);
    }  // while (PopLocalMinima())
  }


  inline void ClipperBase::PushHorz(Active& e)
  {
    e.next_in_sel = (sel_ ? sel_ : nullptr);
    sel_ = &e;
  }


  inline bool ClipperBase::PopHorz(Active*& e)
  {
    e = sel_;
    if (!e) return false;
    sel_ = sel_->next_in_sel;
    return true;
  }


  OutPt* ClipperBase::AddLocalMinPoly(Active& e1, Active& e2,
    const Point64& pt, bool is_new)
  {
    OutRec* outrec = NewOutRec();
    e1.outrec = outrec;
    e2.outrec = outrec;

    if (IsOpen(e1))
    {
      outrec->owner = nullptr;
      outrec->is_open = true;
      if (e1.wind_dx > 0)
        SetSides(*outrec, e1, e2);
      else
        SetSides(*outrec, e2, e1);
    }
    else
    {
      Active* prevHotEdge = GetPrevHotEdge(e1);
      //e.windDx is the winding direction of the **input** paths
      //and unrelated to the winding direction of output polygons.
      //Output orientation is determined by e.outrec.frontE which is
      //the ascending edge (see AddLocalMinPoly).
      if (prevHotEdge)
      {
        if (using_polytree_)
          SetOwner(outrec, prevHotEdge->outrec);
        if (OutrecIsAscending(prevHotEdge) == is_new)
          SetSides(*outrec, e2, e1);
        else
          SetSides(*outrec, e1, e2);
      }
      else
      {
        outrec->owner = nullptr;
        if (is_new)
          SetSides(*outrec, e1, e2);
        else
          SetSides(*outrec, e2, e1);
      }
    }

    OutPt* op = NewOutPt(pt, outrec);
    outrec->pts = op;
    return op;
  }


  OutPt* ClipperBase::AddLocalMaxPoly(Active& e1, Active& e2, const Point64& pt)
  {
    if (IsJoined(e1)) Split(e1, pt);
    if (IsJoined(e2)) Split(e2, pt);

    if (IsFront(e1) == IsFront(e2))
    {
      if (IsOpenEnd(e1))
        SwapFrontBackSides(*e1.outrec);
      else if (IsOpenEnd(e2))
        SwapFrontBackSides(*e2.outrec);
      else
      {
        succeeded_ = false;
        return nullptr;
      }
    }

    OutPt* result = AddOutPt(e1, pt);
    if (e1.outrec == e2.outrec)
    {
      OutRec& outrec = *e1.outrec;
      outrec.pts = result;

      if (using_polytree_)
      {
        Active* e = GetPrevHotEdge(e1);
        outrec.is_sweep_ring = true;
        outrec.is_sweep_outer = IsFront(e1);

        if (!e)
          outrec.owner = nullptr;
        else
          SetOwner(&outrec, e->outrec);

        // nb: outRec.owner here is likely NOT the real
        // owner but this will be checked in RecursiveCheckOwners()
      }

      UncoupleOutRec(e1);
      result = outrec.pts;
      if (outrec.owner && !outrec.owner->front_edge)
        outrec.owner = GetRealOutRec(outrec.owner);
    }
    //and to preserve the winding orientation of outrec ...
    else if (IsOpen(e1))
    {
      if (e1.wind_dx < 0)
        JoinOutrecPaths(e1, e2);
      else
        JoinOutrecPaths(e2, e1);
    }
    else if (e1.outrec->idx < e2.outrec->idx)
      JoinOutrecPaths(e1, e2);
    else
      JoinOutrecPaths(e2, e1);
    return result;
  }

  void ClipperBase::JoinOutrecPaths(Active& e1, Active& e2)
  {
    //join e2 outrec path onto e1 outrec path and then delete e2 outrec path
    //pointers. (NB Only very rarely do the joining ends share the same coords.)
    OutPt* p1_st = e1.outrec->pts;
    OutPt* p2_st = e2.outrec->pts;
    OutPt* p1_end = p1_st->next;
    OutPt* p2_end = p2_st->next;
    if (IsFront(e1))
    {
      p2_end->prev = p1_st;
      p1_st->next = p2_end;
      p2_st->next = p1_end;
      p1_end->prev = p2_st;
      e1.outrec->pts = p2_st;
      e1.outrec->front_edge = e2.outrec->front_edge;
      if (e1.outrec->front_edge)
        e1.outrec->front_edge->outrec = e1.outrec;
    }
    else
    {
      p1_end->prev = p2_st;
      p2_st->next = p1_end;
      p1_st->next = p2_end;
      p2_end->prev = p1_st;
      e1.outrec->back_edge = e2.outrec->back_edge;
      if (e1.outrec->back_edge)
        e1.outrec->back_edge->outrec = e1.outrec;
    }

    //after joining, the e2.OutRec must contains no vertices ...
    e2.outrec->front_edge = nullptr;
    e2.outrec->back_edge = nullptr;
    e2.outrec->pts = nullptr;

    if (IsOpenEnd(e1))
    {
      e2.outrec->pts = e1.outrec->pts;
      e1.outrec->pts = nullptr;
    }
    else
    {
      SetOwner(e2.outrec, e1.outrec);
      e2.outrec->is_joined = !e2.outrec->is_open;
    }

    //and e1 and e2 are maxima and are about to be dropped from the Actives list.
    e1.outrec = nullptr;
    e2.outrec = nullptr;
  }

  OutRec* ClipperBase::NewOutRec()
  {
    // OutRecs come from the back of the arena so they stay together rather
    // than being scattered among OutPts, which measured faster on large inputs
    OutRec* result = arena_.NewAtBack<OutRec>();
    result->idx = outrec_list_.size();
    outrec_list_.emplace_back(result);
    result->pts = nullptr;
    result->owner = nullptr;
    result->polypath = nullptr;
    result->is_open = false;
    result->splits = nullptr;
    return result;
  }


  inline OutPt* ClipperBase::NewOutPt(const Point64& pt, OutRec* outrec)
  {
    OutPt* op = arena_.New<OutPt>(pt, outrec);
#ifdef USINGZ
    if (collect_crossing_ops_) crossing_ops_.push_back(op);
#endif
    return op;
  }


  inline OutPt* ClipperBase::DuplicateOp(OutPt* op, bool insert_after)
  {
    OutPt* result = NewOutPt(op->pt, op->outrec);
    if (insert_after)
    {
      result->next = op->next;
      result->next->prev = result;
      result->prev = op;
      op->next = result;
    }
    else
    {
      result->prev = op->prev;
      result->prev->next = result;
      result->next = op;
      op->prev = result;
    }
    return result;
  }


  OutPt* ClipperBase::AddOutPt(const Active& e, const Point64& pt)
  {
    OutPt* new_op = nullptr;

    //Outrec.OutPts: a circular doubly-linked-list of POutPt where ...
    //op_front[.Prev]* ~~~> op_back & op_back == op_front.Next
    OutRec* outrec = e.outrec;
    bool to_front = IsFront(e);
    OutPt* op_front = outrec->pts;
    OutPt* op_back = op_front->next;

    if (to_front)
    {
      if (pt == op_front->pt)
        return op_front;
    }
    else if (pt == op_back->pt)
      return op_back;

    new_op = NewOutPt(pt, outrec);
    op_back->prev = new_op;
    new_op->prev = op_front;
    new_op->next = op_back;
    op_front->next = new_op;
    if (to_front) outrec->pts = new_op;
    return new_op;
  }

  void ClipperBase::CleanCollinear(OutRec* outrec)
  {
    outrec = GetRealOutRec(outrec);
    if (!outrec || outrec->is_open) return;

    // Orca: edge runs, the ring's points change below
    if (outrec->idx < ring_runs_.size()) ring_runs_[outrec->idx].is_known = false;

    // rings split off while cleaning are triangles, which cleaning leaves as they are, so by a twist's turn every ring
    // but the pending twists has its final winding
    const bool judged = outrec->is_pending;

    if (!outrec->pts || outrec->pts->next == outrec->pts || outrec->pts->next == outrec->pts->prev ||
      (outrec->is_pending && !IsTwistARegion(outrec)))
    {
      DisposeOutPts(outrec);
      return;
    }

    outrec->is_pending = false;

    OutPt* startOp = outrec->pts, * op2 = startOp;
    for (; ; )
    {
      //NB if preserveCollinear == true, then only remove 180 deg. spikes
      if (IsCollinear(op2->prev->pt, op2->pt, op2->next->pt) &&
        (op2->pt == op2->prev->pt ||
          op2->pt == op2->next->pt || !preserve_collinear_ ||
          DotProduct(op2->prev->pt, op2->pt, op2->next->pt) < 0))
      {

        if (op2 == outrec->pts) outrec->pts = op2->prev;

        op2 = DisposeOutPt(op2);
        if (op2->next == op2 || op2->next == op2->prev)
        {
          DisposeOutPts(outrec);
          return;
        }
        startOp = op2;
        continue;
      }
      op2 = op2->next;
      if (op2 == startOp) break;
    }
    FixSelfIntersects(outrec);

    // a very small triangle, whether cleaning or splitting left it, stays only where the input shows it's a region.
    // It waits at the end of the list for a twist around it to be judged, and then lies inside it if it stays.
    if (judged || !outrec->pts || !IsVerySmallTriangle(*outrec->pts)) return;

    OutRec* twist = nullptr;

    if (IsTwistARegion(outrec, &twist)) return;

    if (!twist)
    {
      DisposeOutPts(outrec);
      return;
    }

    OutRec* later = NewOutRec();
    later->owner = twist;
    later->is_pending = true;
    later->pts = outrec->pts;
    DisposeOutPts(outrec);
    OutPt* op = later->pts;

    do
    {
      op->outrec = later;
      op = op->next;
    } while (op != later->pts);
  }

  static bool IsInRange(const Point64& pt)
  {
    return pt.x <= MAX_COORD && pt.x >= MIN_COORD && pt.y <= MAX_COORD && pt.y >= MIN_COORD;
  }

  // Adds the winding of edge a->b around q, whose coordinates are in half units. Returns false when q is on the edge,
  // or when an end is out of range and the doubled coordinates could overflow.
  static bool AddEdgeWinding(const Point64& a, const Point64& b, const Point64& q, int& wind)
  {
    if (!IsInRange(a) || !IsInRange(b)) return false;

    const Point64 a2(2 * a.x, 2 * a.y), b2(2 * b.x, 2 * b.y);

    if ((a2.y <= q.y) == (b2.y <= q.y))
      return !(a2.y == q.y && (a2.x == q.x || (b2.y == q.y && (a2.x < q.x) != (b2.x < q.x))));

    const int side = CrossProductSign(a2, b2, q);

    if (side == 0) return false;

    if ((b2.y > a2.y) == (side > 0)) wind += side;

    return true;
  }

  static bool IsFilledWinding(int wind, FillRule fillrule)
  {
    switch (fillrule)
    {
    case FillRule::EvenOdd: return wind & 1;
    case FillRule::NonZero: return wind != 0;
    case FillRule::Positive: return wind > 0;
    default: return wind < 0;
    }
  }

  // Whether segment a-b meets the interior of triangle t or runs along part of one of its sides, by exact separating
  // axes
  static bool SegmentEntersTriangle(const Point64* t, const Point64& a, const Point64& b)
  {
    if (a == b) return false;

    const int orient = CrossProductSign(t[0], t[1], t[2]);
    bool along_side = false;
    int below = 0, above = 0;

    for (int i = 0; i < 3; ++i)
    {
      const int side_a = CrossProductSign(t[i], t[(i + 1) % 3], a);
      const int side_b = CrossProductSign(t[i], t[(i + 1) % 3], b);

      if (side_a == 0 && side_b == 0)
        along_side = true;
      else if (side_a != orient && side_b != orient)
        return false;

      const int side = CrossProductSign(a, b, t[i]);
      below += side < 0;
      above += side > 0;
    }

    return along_side || (below && above);
  }

  // Orca: adds the edges from one node to the next one that is_end holds for, in runs short enough to be passed over by
  // their bounds. Returns whether every node after the first is in range.
  template <typename Node, typename IsEnd>
  static bool AddEdgeRuns(const Node* first, PathType polytype, IsEnd is_end, Vector<EdgeRun<Node>>& runs)
  {
    constexpr size_t max_count = 32;
    bool is_in_range = true;
    const Node* node = first;

    do
    {
      EdgeRun<Node> run{ node, 0, Rect64(node->pt.x, node->pt.y, node->pt.x, node->pt.y), polytype };

      do
      {
        node = node->next;
        ++run.count;
        run.bounds += Rect64(node->pt.x, node->pt.y, node->pt.x, node->pt.y);
        is_in_range = is_in_range && IsInRange(node->pt);
      } while (run.count < max_count && !is_end(node));

      runs.push_back(run);
    } while (!is_end(node));

    return is_in_range;
  }

  // Orca: edge runs, this and the next function
  void ClipperBase::FindInputRuns()
  {
    for (const auto& lm : minima_list_)
    {
      if (lm.is_open) continue;

      // each closed path's edges run from one local minimum to the next
      const bool is_in_range = AddEdgeRuns<Vertex>(lm.vertex, lm.polytype,
        [](const Vertex* v) { return (v->flags & VertexFlags::LocalMin) != VertexFlags::Empty; }, input_runs_);
      is_input_in_range_ = is_input_in_range_ && is_in_range;
    }
  }

  const RingRuns& ClipperBase::GetRingRuns(const OutRec* ring)
  {
    if (ring->idx >= ring_runs_.size()) ring_runs_.resize(outrec_list_.size());

    RingRuns& result = ring_runs_[ring->idx];

    if (result.is_known) return result;

    result = RingRuns();
    result.is_known = true;
    result.first = output_runs_.size();

    if (!ring->is_open && IsValidClosedPath(ring->pts))
    {
      result.is_in_range = AddEdgeRuns<OutPt>(ring->pts, PathType::Subject,
        [ring](const OutPt* op) { return op == ring->pts; }, output_runs_);
    }

    result.count = output_runs_.size() - result.first;

    for (size_t i = result.first; i < output_runs_.size(); ++i) result.bounds += output_runs_[i].bounds;

    return result;
  }

  // Rounding a neck narrower than a unit can twist it into an X, leaving a triangular loop beyond it with the
  // opposite sign. The loop is a real region when, at a point q inside it and inside the rest of the ring, the
  // input's answer is the one the loop claims, and no point of the loop farther than near_dist from the input can
  // differ from q. The answer changes only across input edges and the ring's winding only across its own edges, so
  // each such edge entering the loop may leave beyond it, as seen from q, only a piece within near_dist of one input
  // edge. No other ring may enter the loop. A path or ring wholly inside the loop and beyond near_dist of its sides
  // is left out, its winding at q too, since the loop claims only the region around it. A PolyTree may already have
  // nested such a ring under the rest of the ring instead of under the loop, so there it still counts.
  bool ClipperBase::IsTwistARegion(OutRec* twist, OutRec** waits_for)
  {
    // a point nearer than this to an input edge may lie on either side of the rounded output's boundary
    constexpr double near_dist = 0.7;
    // relative to ip, doubles below this give distances to within a thousandth of a unit
    constexpr int64_t local_limit = int64_t(1) << 40;
    const OutRec* outrec = twist->is_twist ? twist->owner : nullptr;
    const Point64 ip = twist->pts->pt;
    const Point64 corners[3] = { ip, twist->pts->next->pt, twist->pts->next->next->pt };
    const auto is_local = [&ip](const Point64& pt)
    {
      return std::abs(pt.x - ip.x) < local_limit && std::abs(pt.y - ip.y) < local_limit;
    };
    const auto is_near = [&ip](const Point64& pt, const Point64& s0, const Point64& s1)
    {
      const auto local = [&ip](const Point64& p) { return PointD(double(p.x - ip.x), double(p.y - ip.y)); };
      const PointD p = local(pt);
      return DistanceSqr(p, GetClosestPointOnSegment(p, local(s0), local(s1))) < near_dist * near_dist;
    };

    if (!std::all_of(corners, corners + 3, IsInRange) || !is_local(corners[1]) || !is_local(corners[2])) return false;

    // a small triangle is a region only when it has room for a point near_dist from each of its sides
    if (IsVerySmallTriangle(*twist->pts))
    {
      // from the close pair, whose differences are at most 1, the doubled area is exact
      const int k = PtsReallyClose(corners[0], corners[1]) ? 0 : PtsReallyClose(corners[1], corners[2]) ? 1 : 2;
      const Point64& a = corners[k], & b = corners[(k + 1) % 3], & c = corners[(k + 2) % 3];
      const int64_t twice_area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
      const double perimeter =
        std::sqrt(DistanceSqr(a, b)) + std::sqrt(DistanceSqr(b, c)) + std::sqrt(DistanceSqr(c, a));

      if (double(std::llabs(twice_area)) < near_dist * perimeter) return false;
    }

    // q is the loop's centroid, rounded to half units
    const Point64 q(2 * ip.x + std::llround(2.0 * double(corners[1].x - ip.x + corners[2].x - ip.x) / 3),
      2 * ip.y + std::llround(2.0 * double(corners[1].y - ip.y + corners[2].y - ip.y) / 3));
    const int orient = CrossProductSign(corners[0], corners[1], corners[2]);
    int loop_wind = 0;

    for (int i = 0; i < 3; ++i)
      if (!AddEdgeWinding(corners[i], corners[(i + 1) % 3], q, loop_wind)) return false;

    const auto is_strictly_inside = [&corners, orient](const Point64& pt)
    {
      return CrossProductSign(corners[0], corners[1], pt) == orient &&
        CrossProductSign(corners[1], corners[2], pt) == orient &&
        CrossProductSign(corners[2], corners[0], pt) == orient;
    };
    // the part of the loop beyond u-v from q is its corners there and a chord that u-v spans when neither end is
    // inside the loop, so it's all near s0-s1 when they are
    const auto cut_is_near = [&](const Point64& u, const Point64& v, const Point64& s0, const Point64& s1)
    {
      const int q_side = CrossProductSign(Point64(2 * u.x, 2 * u.y), Point64(2 * v.x, 2 * v.y), q);
      return !is_strictly_inside(u) && !is_strictly_inside(v) && is_near(u, s0, s1) && is_near(v, s0, s1) &&
        std::all_of(corners, corners + 3,
          [&](const Point64& c) { return CrossProductSign(u, v, c) * q_side > 0 || is_near(c, s0, s1); });
    };
    // edges outside these bounds can't come within near_dist of the loop
    const int64_t left = std::min({ corners[0].x, corners[1].x, corners[2].x }) - 1;
    const int64_t right = std::max({ corners[0].x, corners[1].x, corners[2].x }) + 1;
    const int64_t top = std::min({ corners[0].y, corners[1].y, corners[2].y }) - 1;
    const int64_t bottom = std::max({ corners[0].y, corners[1].y, corners[2].y }) + 1;
    // a path or ring only partly this deep still vetoes the loop at its edge with exactly one deep end
    const auto is_deep = [&](const Point64& pt)
    {
      return pt.x > left && pt.x < right && pt.y > top && pt.y < bottom && is_strictly_inside(pt) &&
        std::all_of(corners, corners + 3, [&](const Point64& c)
          { return PerpendicDistFromLineSqrd(pt, c, corners[(&c - corners + 1) % 3]) >= near_dist * near_dist; });
    };
    // Orca: edge runs. Edges wholly above, below or left of these bounds neither enter the loop nor wind round q,
    // while those wholly right of them may wind round it.
    const auto is_apart = [&](const Rect64& r) { return r.bottom < top || r.top > bottom || r.right < left; };
    std::vector<std::pair<Point64, Point64>> near_edges;
    int wind[2] = { 0, 0 };

    if (input_runs_.empty()) FindInputRuns();

    if (!is_input_in_range_) return false;

    for (const EdgeRun<Vertex>& run : input_runs_)
    {
      if (is_apart(run.bounds)) continue;

      int& w = wind[run.polytype == PathType::Clip];
      const Vertex* v = run.first;

      for (size_t i = 0; i < run.count; ++i, v = v->next)
      {
        const Point64& u0 = v->pt;
        const Point64& u1 = v->next->pt;
        const bool deep = is_deep(u0) && is_deep(u1);

        if (!deep && !AddEdgeWinding(u0, u1, q, w)) return false;

        if (!deep && std::max(u0.x, u1.x) >= left && std::min(u0.x, u1.x) <= right &&
          std::max(u0.y, u1.y) >= top && std::min(u0.y, u1.y) <= bottom)
        {
          const bool local = is_local(u0) && is_local(u1);

          if (SegmentEntersTriangle(corners, u0, u1) && (!local || !cut_is_near(u0, u1, u0, u1))) return false;

          if (local) near_edges.emplace_back(u0, u1);
        }
      }
    }

    int rest_wind = 0, other_wind = 0;

    for (OutRec* ring : outrec_list_)
    {
      if (ring == twist) continue;

      const RingRuns& runs = GetRingRuns(ring);

      if (runs.count == 0) continue;

      if (!runs.is_in_range) return false;

      // a closed ring doesn't wind round a point outside its bounds
      if (is_apart(runs.bounds) || runs.bounds.left > right) continue;

      int twist_wind = 0;
      int& ring_wind = ring == outrec ? rest_wind : ring->is_pending ? twist_wind : other_wind;

      for (size_t i = runs.first; i < runs.first + runs.count; ++i)
      {
        if (is_apart(output_runs_[i].bounds)) continue;

        const OutPt* op = output_runs_[i].first;

        for (size_t j = 0; j < output_runs_[i].count; ++j, op = op->next)
        {
          const Point64& u = op->pt;
          const Point64& v = op->next->pt;
          const bool deep = ring != outrec && !using_polytree_ && is_deep(u) && is_deep(v);

          if (!deep && !AddEdgeWinding(u, v, q, ring_wind)) return false;

          if (!deep && SegmentEntersTriangle(corners, u, v) && (ring != outrec || !is_local(u) || !is_local(v) ||
            std::none_of(near_edges.begin(), near_edges.end(),
              [&](const auto& s) { return cut_is_near(u, v, s.first, s.second); }))) return false;
        }
      }

      // a twist not yet judged may still go, so a small triangle waits for it
      if (twist_wind != 0)
      {
        if (!waits_for) return false;

        *waits_for = ring;
      }
    }

    if (waits_for && *waits_for) return false;

    // inside an outer ring the loop claims a hole with nothing else there, and inside a hole ring an island. In a
    // PolyTree the loop becomes a child of the ring, so the ring must be at the depth its winding claims.
    if (!outrec)
    {
      // a lone small triangle claims an island where nothing else is filled, or a hole in one outer ring
      if (loop_wind == 0 || other_wind != (loop_wind > 0 ? 0 : 1)) return false;

      rest_wind = -loop_wind;
    }
    else if (loop_wind == 0 || rest_wind != -loop_wind || other_wind != (rest_wind > 0 ? 0 : 1) ||
      (using_polytree_ && (!outrec->polypath || outrec->polypath->IsHole() != (rest_wind < 0)))) return false;

    const bool subj = IsFilledWinding(wind[0], fillrule_), clip = IsFilledWinding(wind[1], fillrule_);

    switch (cliptype_)
    {
    case ClipType::Intersection: return (subj && clip) == (rest_wind < 0);
    case ClipType::Union: return (subj || clip) == (rest_wind < 0);
    case ClipType::Difference: return (subj && !clip) == (rest_wind < 0);
    case ClipType::Xor: return (subj != clip) == (rest_wind < 0);
    default: return false;
    }
  }

  void ClipperBase::DoSplitOp (OutRec* outrec, OutPt* splitOp)
  {
    // splitOp.prev -> splitOp &&
    // splitOp.next -> splitOp.next.next are intersecting
    OutPt* prevOp = splitOp->prev;
    OutPt* nextNextOp = splitOp->next->next;
    outrec->pts = prevOp;

    Point64 ip;
    GetLineIntersectPt(prevOp->pt, splitOp->pt,
      splitOp->next->pt, nextNextOp->pt, ip);

#ifdef USINGZ
    if (zCallback_) zCallback_(prevOp->pt, splitOp->pt,
      splitOp->next->pt, nextNextOp->pt, ip);
#endif
    double area1 = Area(outrec->pts);
    double absArea1 = std::fabs(area1);
    if (absArea1 < 2)
    {
      DisposeOutPts(outrec);
      return;
    }

    double area2 = AreaTriangle(ip, splitOp->pt, splitOp->next->pt);
    double absArea2 = std::fabs(area2);
    outrec->is_sweep_ring = false;

    // de-link splitOp and splitOp.next from the path
    // while inserting the intersection point
    if (ip == prevOp->pt || ip == nextNextOp->pt)
    {
      nextNextOp->prev = prevOp;
      prevOp->next = nextNextOp;
    }
    else
    {
      OutPt* newOp2 = NewOutPt(ip, prevOp->outrec);
      newOp2->prev = prevOp;
      newOp2->next = nextNextOp;
      nextNextOp->prev = newOp2;
      prevOp->next = newOp2;
    }

    // area1 is the path's area *before* splitting, whereas area2 is
    // the area of the triangle containing splitOp & splitOp.next.
    // So the only way for these areas to have the same sign is if
    // the split triangle is larger than the path containing prevOp or
    // if there's more than one self-intersection.
    // A smaller loop of the opposite sign is a twist. It becomes a candidate hole (or island) of the ring, which
    // CleanCollinear discards unless the input shows it is a real region.
    const bool is_twist = absArea2 <= absArea1 && (area2 > 0) != (area1 > 0);

    if (absArea2 >= 1)
    {
      OutRec* newOr = NewOutRec();
      newOr->owner = is_twist ? outrec : outrec->owner;
      newOr->is_twist = is_twist;
      newOr->is_pending = is_twist;

      splitOp->outrec = newOr;
      splitOp->next->outrec = newOr;
      OutPt* newOp = NewOutPt(ip, newOr);
      newOp->prev = splitOp->next;
      newOp->next = splitOp;
      newOr->pts = newOp;
      splitOp->prev = newOp;
      splitOp->next->next = newOp;

      if (using_polytree_ && !is_twist)
      {
        if (Path2ContainsPath1(prevOp, newOp))
        {
          newOr->splits = new OutRecList();
          newOr->splits->emplace_back(outrec);
        }
        else
        {
          if (!outrec->splits) outrec->splits = new OutRecList();
          outrec->splits->emplace_back(newOr);
        }
      }
    }
  }

  void ClipperBase::FixSelfIntersects(OutRec* outrec)
  {
    OutPt* op2 = outrec->pts;
    if (op2->prev == op2->next->next) 
      return; // because triangles can't self-intersect
    for (; ; )
    {
      if (SegmentsIntersect(op2->prev->pt,
        op2->pt, op2->next->pt, op2->next->next->pt))
      {
        if (op2 == outrec->pts || op2->next == outrec->pts)
          outrec->pts = outrec->pts->prev;
        DoSplitOp(outrec, op2);
        if (!outrec->pts) break;
        op2 = outrec->pts;
        if (op2->prev == op2->next->next)
          break; // again, because triangles can't self-intersect
        continue;
      }
      else
        op2 = op2->next;

      if (op2 == outrec->pts) break;
    }
  }


  inline void UpdateOutrecOwner(OutRec* outrec)
  {
    OutPt* opCurr = outrec->pts;
    for (; ; )
    {
      opCurr->outrec = outrec;
      opCurr = opCurr->next;
      if (opCurr == outrec->pts) return;
    }
  }


  OutPt* ClipperBase::StartOpenPath(Active& e, const Point64& pt)
  {
    OutRec* outrec = NewOutRec();
    outrec->is_open = true;

    if (e.wind_dx > 0)
    {
      outrec->front_edge = &e;
      outrec->back_edge = nullptr;
    }
    else
    {
      outrec->front_edge = nullptr;
      outrec->back_edge = &e;
    }

    e.outrec = outrec;

    OutPt* op = NewOutPt(pt, outrec);
    outrec->pts = op;
    return op;
  }

  inline void TrimHorz(Active& horzEdge, bool preserveCollinear)
  {
    bool wasTrimmed = false;
    Point64 pt = NextVertex(horzEdge)->pt;
    while (pt.y == horzEdge.top.y)
    {
      //always trim 180 deg. spikes (in closed paths)
      //but otherwise break if preserveCollinear = true
      if (preserveCollinear &&
        ((pt.x < horzEdge.top.x) != (horzEdge.bot.x < horzEdge.top.x)))
        break;

      horzEdge.vertex_top = NextVertex(horzEdge);
      horzEdge.top = pt;
      wasTrimmed = true;
      if (IsMaxima(horzEdge)) break;
      pt = NextVertex(horzEdge)->pt;
    }

    if (wasTrimmed) SetDx(horzEdge); // +/-infinity
  }


  inline void ClipperBase::UpdateEdgeIntoAEL(Active* e)
  {
    e->bot = e->top;
    e->vertex_top = NextVertex(*e);
    e->top = e->vertex_top->pt;
    e->curr_x = e->bot.x;
    SetDx(*e);

    if (IsJoined(*e)) Split(*e, e->bot);

    if (IsHorizontal(*e))
    {
      if (!IsOpen(*e)) TrimHorz(*e, preserve_collinear_);
      return;
    }

    InsertScanline(*e);

    //rounded TopX values can hide a wrong order between edges leaving a shared
    //vertex, so restore their order here rather than crossing them further on
    Active* prev = e->prev_in_ael;

    while (prev && prev->bot == e->bot && !IsHorizontal(*prev) &&
      CrossProductSign(prev->top, e->bot, e->top) > 0)
    {
      IntersectEdges(*prev, *e, e->bot);
      SwapPositionsInAEL(*prev, *e);
      prev = e->prev_in_ael;
    }

    Active* next = e->next_in_ael;

    while (next && next->bot == e->bot && !IsHorizontal(*next) &&
      CrossProductSign(next->top, e->bot, e->top) < 0)
    {
      IntersectEdges(*e, *next, e->bot);
      SwapPositionsInAEL(*e, *next);
      next = e->next_in_ael;
    }

    CheckJoinLeft(*e, e->bot);
    CheckJoinRight(*e, e->bot, true); // (#500)
  }

  Active* FindEdgeWithMatchingLocMin(Active* e)
  {
    Active* result = e->next_in_ael;
    while (result)
    {
      if (result->local_min == e->local_min) return result;
      else if (!IsHorizontal(*result) && e->bot != result->bot) result = nullptr;
      else result = result->next_in_ael;
    }
    result = e->prev_in_ael;
    while (result)
    {
      if (result->local_min == e->local_min) return result;
      else if (!IsHorizontal(*result) && e->bot != result->bot) return nullptr;
      else result = result->prev_in_ael;
    }
    return result;
  }


  void ClipperBase::IntersectEdges(Active& e1, Active& e2, const Point64& pt)
  {
    //MANAGE OPEN PATH INTERSECTIONS SEPARATELY ...
    if (has_open_paths_ && (IsOpen(e1) || IsOpen(e2)))
    {
      if (IsOpen(e1) && IsOpen(e2)) return;
      Active* edge_o, * edge_c;
      if (IsOpen(e1))
      {
        edge_o = &e1;
        edge_c = &e2;
      }
      else
      {
        edge_o = &e2;
        edge_c = &e1;
      }
      if (IsJoined(*edge_c)) Split(*edge_c, pt); // needed for safety

      if (abs(edge_c->wind_cnt) != 1) return;
      switch (cliptype_)
      {
      case ClipType::Union:
        if (!IsHotEdge(*edge_c)) return;
        break;
      default:
        if (edge_c->local_min->polytype == PathType::Subject)
          return;
      }

      switch (fillrule_)
      {
      case FillRule::Positive: 
        if (edge_c->wind_cnt != 1) return; 
        break;
      case FillRule::Negative: 
        if (edge_c->wind_cnt != -1) return; 
        break;
      default: 
        if (std::abs(edge_c->wind_cnt) != 1) return; 
      }

#ifdef USINGZ
      OutPt* resultOp;
#endif
      //toggle contribution ...
      if (IsHotEdge(*edge_o))
      {
#ifdef USINGZ
        resultOp = AddOutPt(*edge_o, pt);
#else
        AddOutPt(*edge_o, pt);
#endif
        if (IsFront(*edge_o)) edge_o->outrec->front_edge = nullptr;
        else edge_o->outrec->back_edge = nullptr;
        edge_o->outrec = nullptr;
      }

      //horizontal edges can pass under open paths at a LocMins
      else if (pt == edge_o->local_min->vertex->pt &&
        !IsOpenEnd(*edge_o->local_min->vertex))
      {
        //find the other side of the LocMin and
        //if it's 'hot' join up with it ...
        Active* e3 = FindEdgeWithMatchingLocMin(edge_o);
        if (e3 && IsHotEdge(*e3))
        {
          edge_o->outrec = e3->outrec;
          if (edge_o->wind_dx > 0)
            SetSides(*e3->outrec, *edge_o, *e3);
          else
            SetSides(*e3->outrec, *e3, *edge_o);
          return;
        }
        else
#ifdef USINGZ
          resultOp = StartOpenPath(*edge_o, pt);
#else
          StartOpenPath(*edge_o, pt);
#endif
      }
      else
#ifdef USINGZ
        resultOp = StartOpenPath(*edge_o, pt);
#else
        StartOpenPath(*edge_o, pt);
#endif

#ifdef USINGZ
      if (zCallback_) SetZ(*edge_o, *edge_c, resultOp->pt);
#endif
      return;
    } // end of an open path intersection

    //MANAGING CLOSED PATHS FROM HERE ON

    if (IsJoined(e1)) Split(e1, pt);
    if (IsJoined(e2)) Split(e2, pt);

    //UPDATE WINDING COUNTS...

    int old_e1_windcnt, old_e2_windcnt;
    if (e1.local_min->polytype == e2.local_min->polytype)
    {
      if (fillrule_ == FillRule::EvenOdd)
      {
        old_e1_windcnt = e1.wind_cnt;
        e1.wind_cnt = e2.wind_cnt;
        e2.wind_cnt = old_e1_windcnt;
      }
      else
      {
        if (e1.wind_cnt + e2.wind_dx == 0)
          e1.wind_cnt = -e1.wind_cnt;
        else
          e1.wind_cnt += e2.wind_dx;
        if (e2.wind_cnt - e1.wind_dx == 0)
          e2.wind_cnt = -e2.wind_cnt;
        else
          e2.wind_cnt -= e1.wind_dx;
      }
    }
    else
    {
      if (fillrule_ != FillRule::EvenOdd)
      {
        e1.wind_cnt2 += e2.wind_dx;
        e2.wind_cnt2 -= e1.wind_dx;
      }
      else
      {
        e1.wind_cnt2 = (e1.wind_cnt2 == 0 ? 1 : 0);
        e2.wind_cnt2 = (e2.wind_cnt2 == 0 ? 1 : 0);
      }
    }

    switch (fillrule_)
    {
    case FillRule::EvenOdd:
    case FillRule::NonZero:
      old_e1_windcnt = abs(e1.wind_cnt);
      old_e2_windcnt = abs(e2.wind_cnt);
      break;
    default:
      if (fillrule_ == fillpos)
      {
        old_e1_windcnt = e1.wind_cnt;
        old_e2_windcnt = e2.wind_cnt;
      }
      else
      {
        old_e1_windcnt = -e1.wind_cnt;
        old_e2_windcnt = -e2.wind_cnt;
      }
      break;
    }

    const bool e1_windcnt_in_01 = old_e1_windcnt == 0 || old_e1_windcnt == 1;
    const bool e2_windcnt_in_01 = old_e2_windcnt == 0 || old_e2_windcnt == 1;

    if ((!IsHotEdge(e1) && !e1_windcnt_in_01) || 
      (!IsHotEdge(e2) && !e2_windcnt_in_01))
        return;

    //NOW PROCESS THE INTERSECTION ...
#ifdef USINGZ
    OutPt* resultOp = nullptr;
#endif
    //if both edges are 'hot' ...
    if (IsHotEdge(e1) && IsHotEdge(e2))
    {
      if ((old_e1_windcnt != 0 && old_e1_windcnt != 1) || (old_e2_windcnt != 0 && old_e2_windcnt != 1) ||
        (e1.local_min->polytype != e2.local_min->polytype && cliptype_ != ClipType::Xor))
      {
#ifdef USINGZ
        resultOp = AddLocalMaxPoly(e1, e2, pt);
        if (zCallback_ && resultOp) SetZ(e1, e2, resultOp->pt);
#else
        AddLocalMaxPoly(e1, e2, pt);
#endif
      }
      else if (IsFront(e1) || (e1.outrec == e2.outrec))
      {
        //this 'else if' condition isn't strictly needed but
        //it's sensible to split polygons that only touch at
        //a common vertex (not at common edges).

#ifdef USINGZ
        resultOp = AddLocalMaxPoly(e1, e2, pt);
        OutPt* op2 = AddLocalMinPoly(e1, e2, pt);
        if (zCallback_ && resultOp) SetZ(e1, e2, resultOp->pt);
        if (zCallback_) SetZ(e1, e2, op2->pt);
#else
        AddLocalMaxPoly(e1, e2, pt);
        AddLocalMinPoly(e1, e2, pt);
#endif
      }
      else
      {
#ifdef USINGZ
        resultOp = AddOutPt(e1, pt);
        OutPt* op2 = AddOutPt(e2, pt);
        if (zCallback_)
        {
          SetZ(e1, e2, resultOp->pt);
          SetZ(e1, e2, op2->pt);
        }
#else
        AddOutPt(e1, pt);
        AddOutPt(e2, pt);
#endif
        SwapOutrecs(e1, e2);
      }
    }
    else if (IsHotEdge(e1))
    {
#ifdef USINGZ
      resultOp = AddOutPt(e1, pt);
      if (zCallback_) SetZ(e1, e2, resultOp->pt);
#else
      AddOutPt(e1, pt);
#endif
      SwapOutrecs(e1, e2);
    }
    else if (IsHotEdge(e2))
    {
#ifdef USINGZ
      resultOp = AddOutPt(e2, pt);
      if (zCallback_) SetZ(e1, e2, resultOp->pt);
#else
      AddOutPt(e2, pt);
#endif
      SwapOutrecs(e1, e2);
    }
    else
    {
      int64_t e1Wc2, e2Wc2;
      switch (fillrule_)
      {
      case FillRule::EvenOdd:
      case FillRule::NonZero:
        e1Wc2 = abs(e1.wind_cnt2);
        e2Wc2 = abs(e2.wind_cnt2);
        break;
      default:
        if (fillrule_ == fillpos)
        {
          e1Wc2 = e1.wind_cnt2;
          e2Wc2 = e2.wind_cnt2;
        }
        else
        {
          e1Wc2 = -e1.wind_cnt2;
          e2Wc2 = -e2.wind_cnt2;
        }
        break;
      }

      if (!IsSamePolyType(e1, e2))
      {
#ifdef USINGZ
        resultOp = AddLocalMinPoly(e1, e2, pt, false);
        if (zCallback_) SetZ(e1, e2, resultOp->pt);
#else
        AddLocalMinPoly(e1, e2, pt, false);
#endif
      }
      else if (old_e1_windcnt == 1 && old_e2_windcnt == 1)
      {
#ifdef USINGZ
        resultOp = nullptr;
#endif
        switch (cliptype_)
        {
        case ClipType::Union:
          if (e1Wc2 <= 0 && e2Wc2 <= 0)
#ifdef USINGZ
            resultOp = AddLocalMinPoly(e1, e2, pt, false);
#else
            AddLocalMinPoly(e1, e2, pt, false);
#endif
          break;
        case ClipType::Difference:
          if (((GetPolyType(e1) == PathType::Clip) && (e1Wc2 > 0) && (e2Wc2 > 0)) ||
            ((GetPolyType(e1) == PathType::Subject) && (e1Wc2 <= 0) && (e2Wc2 <= 0)))
          {
#ifdef USINGZ
            resultOp = AddLocalMinPoly(e1, e2, pt, false);
#else
            AddLocalMinPoly(e1, e2, pt, false);
#endif
          }
          break;
        case ClipType::Xor:
#ifdef USINGZ
          resultOp = AddLocalMinPoly(e1, e2, pt, false);
#else
          AddLocalMinPoly(e1, e2, pt, false);
#endif
          break;
        default:
          if (e1Wc2 > 0 && e2Wc2 > 0)
#ifdef USINGZ
            resultOp = AddLocalMinPoly(e1, e2, pt, false);
#else
            AddLocalMinPoly(e1, e2, pt, false);
#endif
          break;
        }
#ifdef USINGZ
        if (resultOp && zCallback_) SetZ(e1, e2, resultOp->pt);
#endif
      }
    }
  }

  inline void ClipperBase::DeleteFromAEL(Active& e)
  {
    Active* prev = e.prev_in_ael;
    Active* next = e.next_in_ael;
    if (!prev && !next && (&e != actives_)) return;  // already deleted
    if (prev)
      prev->next_in_ael = next;
    else
      actives_ = next;
    if (next) next->prev_in_ael = prev;
    --active_count_;

    MarkChanged(prev);  // Orca: tracked meetings
    e.meet_y = std::numeric_limits<int64_t>::min();

    // cleared so that a repeat call still sees the edge as deleted
    e.prev_in_ael = nullptr;
    e.next_in_ael = nullptr;
    e.jump = free_actives_;
    free_actives_ = &e;
  }


  //e, at AEL position i, is left of max_x, the largest curr_x before it. Grows or starts the window that
  //ends at e so that it holds every earlier edge further right, merging the windows it reaches.
  void ClipperBase::AddToSelWindow(Active& e, size_t i, int64_t max_x)
  {
    const int64_t x = e.curr_x;
    size_t lo = i;
    Active* first = &e;

    for (;;)
    {
      const size_t base = sel_windows_.empty() ? 0 : sel_windows_.back().hi;

      for (Active* prev = first->prev_in_ael; lo > base && prev->curr_x > x; prev = prev->prev_in_ael)
      {
        first = prev;
        --lo;
      }

      if (lo > base || sel_windows_.empty() || sel_windows_.back().max_x <= x) break;

      lo = sel_windows_.back().lo;
      first = sel_windows_.back().first;
      sel_windows_.pop_back();
    }

    sel_windows_.push_back({ lo, i + 1, max_x, first });
  }

  // returns true when the edges are still sorted by curr_x (ie no intersections)
  inline bool ClipperBase::AdjustCurrXAndFindSelWindows(const int64_t top_y)
  {
    Active* e = actives_;
    sel_windows_.clear();
    Active** top_tail = &top_edges_;
    int64_t max_x = std::numeric_limits<int64_t>::min();
    size_t i = 0;

    while (e)
    {
      // it is safe to ignore 'joined' edges here because
      // if necessary they will be split in IntersectEdges()
      // Every edge spans the scanbeam, so this matches TopX() with one test. A vertical
      // edge has dx == +/-0.0 and gets bot.x from the formula.
      assert(e->top.y <= top_y && top_y < e->bot.y);
      int64_t x;

      if (top_y == e->top.y)
      {
        x = e->top.x;
        *top_tail = e;
        top_tail = &e->next_at_top;
      }
      else
        x = e->bot.x + RoundToInt64(e->dx * (top_y - e->bot.y));

      e->curr_x = x;

      if (x < max_x) AddToSelWindow(*e, i, max_x);
      else max_x = x;

      e = e->next_in_ael;
      ++i;
    }

    *top_tail = nullptr;
    return sel_windows_.empty();
  }

  bool ClipperBase::ExecuteInternal(ClipType ct, FillRule fillrule, bool use_polytrees)
  {
    cliptype_ = ct;
    fillrule_ = fillrule;
    using_polytree_ = use_polytrees;
    Reset();
    int64_t y;
    if (ct == ClipType::NoClip || !PopScanline(y)) return true;

    while (succeeded_)
    {
      if (has_locmin_ && locmin_y_ == y) InsertLocalMinimaIntoAEL(y);  // Orca: scanline list

      Active* e;
      while (PopHorz(e)) DoHorizontal(*e);
      if (horz_seg_list_.size() > 0)
      {
        ConvertHorzSegsToJoins();
        horz_seg_list_.clear();
      }
      bot_y_ = y;  // bot_y_ == bottom of scanbeam
      if (!PopScanline(y)) break;  // y new top of scanbeam
      DoIntersections(y);
      DoTopOfScanbeam(y);
      while (PopHorz(e)) DoHorizontal(*e);
    }
    if (succeeded_) ProcessHorzJoins();
    return succeeded_;
  }

  inline void FixOutRecPts(OutRec* outrec)
  {
    OutPt* op = outrec->pts;
    do {
      op->outrec = outrec;
      op = op->next;
    } while (op != outrec->pts);
  }

  inline bool SetHorzSegHeadingForward(HorzSegment& hs, OutPt* opP, OutPt* opN)
  {
    if (opP->pt.x == opN->pt.x) return false;
    if (opP->pt.x < opN->pt.x)
    {
      hs.left_op = opP;
      hs.right_op = opN;
      hs.left_to_right = true;
    }
    else
    {
      hs.left_op = opN;
      hs.right_op = opP;
      hs.left_to_right = false;
    }
    return true;
  }

  inline bool UpdateHorzSegment(HorzSegment& hs)
  {
    OutPt* op = hs.left_op;
    OutRec* outrec = GetRealOutRec(op->outrec);
    bool outrecHasEdges = outrec->front_edge;
    int64_t curr_y = op->pt.y;
    OutPt* opP = op, * opN = op;
    if (outrecHasEdges)
    {
      OutPt* opA = outrec->pts, * opZ = opA->next;
      while (opP != opZ && opP->prev->pt.y == curr_y)
        opP = opP->prev;
      while (opN != opA && opN->next->pt.y == curr_y)
        opN = opN->next;
    }
    else
    {
      while (opP->prev != opN && opP->prev->pt.y == curr_y)
        opP = opP->prev;
      while (opN->next != opP && opN->next->pt.y == curr_y)
        opN = opN->next;
    }
    bool result =
      SetHorzSegHeadingForward(hs, opP, opN) &&
      !hs.left_op->horz;

    if (result)
      hs.left_op->horz = &hs;
    else
      hs.right_op = nullptr; // (for sorting)
    return result;
  }

  void ClipperBase::ConvertHorzSegsToJoins()
  {
    auto j = std::count_if(horz_seg_list_.begin(),
      horz_seg_list_.end(),
      [](HorzSegment& hs) { return UpdateHorzSegment(hs); });
    if (j < 2) return;

    std::stable_sort(horz_seg_list_.begin(), horz_seg_list_.end(), HorzSegSorter());

    HorzSegmentList::iterator hs1 = horz_seg_list_.begin(), hs2;
    HorzSegmentList::iterator hs_end = hs1 +j;
    HorzSegmentList::iterator hs_end1 = hs_end - 1;

    for (; hs1 != hs_end1; ++hs1)
    {
      for (hs2 = hs1 + 1; hs2 != hs_end; ++hs2)
      {
        if ((hs2->left_op->pt.x >= hs1->right_op->pt.x) ||
          (hs2->left_to_right == hs1->left_to_right) ||
          (hs2->right_op->pt.x <= hs1->left_op->pt.x)) continue;
        int64_t curr_y = hs1->left_op->pt.y;
        if (hs1->left_to_right)
        {
          while (hs1->left_op->next->pt.y == curr_y &&
            hs1->left_op->next->pt.x <= hs2->left_op->pt.x)
            hs1->left_op = hs1->left_op->next;
          while (hs2->left_op->prev->pt.y == curr_y &&
            hs2->left_op->prev->pt.x <= hs1->left_op->pt.x)
            hs2->left_op = hs2->left_op->prev;
          HorzJoin join = HorzJoin(
            DuplicateOp(hs1->left_op, true),
            DuplicateOp(hs2->left_op, false));
          horz_join_list_.emplace_back(join);
        }
        else
        {
          while (hs1->left_op->prev->pt.y == curr_y &&
            hs1->left_op->prev->pt.x <= hs2->left_op->pt.x)
            hs1->left_op = hs1->left_op->prev;
          while (hs2->left_op->next->pt.y == curr_y &&
            hs2->left_op->next->pt.x <= hs1->left_op->pt.x)
            hs2->left_op = hs2->left_op->next;
          HorzJoin join = HorzJoin(
            DuplicateOp(hs2->left_op, true),
            DuplicateOp(hs1->left_op, false));
          horz_join_list_.emplace_back(join);
        }
      }
    }
  }

  void MoveSplits(OutRec* fromOr, OutRec* toOr)
  {
    if (!toOr->splits) toOr->splits = new OutRecList();
    OutRecList::iterator orIter = fromOr->splits->begin();
    for (; orIter != fromOr->splits->end(); ++orIter)
      if (toOr != *orIter) // #987
        toOr->splits->emplace_back(*orIter);
    fromOr->splits->clear();
  }

  void ClipperBase::ProcessHorzJoins()
  {
    for (const HorzJoin& j : horz_join_list_)
    {
      OutRec* or1 = GetRealOutRec(j.op1->outrec);
      OutRec* or2 = GetRealOutRec(j.op2->outrec);

      OutPt* op1b = j.op1->next;
      OutPt* op2b = j.op2->prev;
      j.op1->next = j.op2;
      j.op2->prev = j.op1;
      op1b->prev = op2b;
      op2b->next = op1b;

      if (or1 == or2) // 'join' is really a split
      {
        or1->is_sweep_ring = false;
        or2 = NewOutRec();
        or2->pts = op1b;
        FixOutRecPts(or2);

        //if or1->pts has moved to or2 then update or1->pts!!
        if (or1->pts->outrec == or2)
        {
          or1->pts = j.op1;
          or1->pts->outrec = or1;
        }

        if (using_polytree_) //#498, #520, #584, D#576, #618
        {          
          if (Path2ContainsPath1(or1->pts, or2->pts))
          {
            //swap or1's & or2's pts
            OutPt* tmp = or1->pts;
            or1->pts = or2->pts;
            or2->pts = tmp;
            FixOutRecPts(or1);
            FixOutRecPts(or2);
            //or2 is now inside or1
            or2->owner = or1;
          }
          else if (Path2ContainsPath1(or2->pts, or1->pts))
          {
            or2->owner = or1;
          }
          else
            or2->owner = or1->owner;

          if (!or1->splits) or1->splits = new OutRecList();
          or1->splits->emplace_back(or2);
        }
        else
          or2->owner = or1;
      }
      else // joining, not splitting
      {
        if (!or2->is_sweep_ring || or1->is_sweep_outer != or2->is_sweep_outer) or1->is_sweep_ring = false;

        // the sweep's side tests against or2 say nothing about or1, so a chain through or2 must stop
        or2->is_sweep_ring = false;
        or2->pts = nullptr;
        if (using_polytree_)
        {
          SetOwner(or2, or1);
          if (or2->splits) 
            MoveSplits(or2, or1); //#618
        }
        else
          or2->owner = or1;
      }
    }
  }

  // Orca: finds the neighbours that are out of order at the top of the scanbeam, by their left edges.
  bool ClipperBase::FindCrossedEdges(const int64_t top_y)
  {
    for (Active* e : changed_edges_)
    {
      e->is_changed = false;
      // not one deleted since
      if (e->prev_in_ael || e->next_in_ael || e == actives_) SetMeeting(*e, bot_y_);
    }

    changed_edges_.clear();
    crossed_edges_.clear();

    while (!meetings_.empty() && meetings_.top().y >= top_y)
    {
      const EdgeEvent meeting = meetings_.top();
      Active& e = *meeting.edge;
      meetings_.pop();

      if (e.meet_y != meeting.y) continue;  // no longer true

      if (TopX(*e.next_in_ael, top_y) < TopX(e, top_y))
      {
        // its crossing changes it, which sets the next meeting
        e.meet_y = std::numeric_limits<int64_t>::min();
        crossed_edges_.push_back(&e);
      }
      else
      {
        // neighbours lying on each other are looked at again at every scanline
        tracking_loss_ += meeting_cost;
        SetMeeting(e, top_y);
      }
    }

    return !crossed_edges_.empty();
  }


  // Orca: finds the intersections of the scanbeam from the edges around the crossed neighbours. Gives up when these are
  // too many, or when two intersections share a point: the order of those depends on the positions in the AEL.
  bool ClipperBase::BuildNearIntersectList(const int64_t top_y)
  {
    constexpr size_t max_edges = 64;
    sel_order_.clear();
    for (Active* e : crossed_edges_) e->is_crossed = true;
    size_t count = 0;

    // Mark the ranges of edges that may change places. A range takes in every neighbour that is out of
    // order with one of its edges, and any other range it meets.
    for (Active* crossed : crossed_edges_)
    {
      if (crossed->is_near) continue;
      Active* first = crossed, * last = crossed;
      int64_t min_x = std::numeric_limits<int64_t>::max(), max_x = std::numeric_limits<int64_t>::min();
      auto take = [&](Active& e)
      {
        max_x = std::max(max_x, e.curr_x);
        min_x = std::min(min_x, e.curr_x);
        e.is_near = true;
        ++count;
      };
      crossed->curr_x = TopX(*crossed, top_y);
      take(*crossed);

      for (bool is_growing = true; is_growing && count <= max_edges;)
      {
        is_growing = false;

        for (Active* e = last->next_in_ael; e && count <= max_edges; e = e->next_in_ael)
        {
          e->curr_x = TopX(*e, top_y);
          if (e->curr_x >= max_x && !e->is_crossed && !e->is_near) break;
          take(*e);
          last = e;
          is_growing = true;
        }

        for (Active* e = first->prev_in_ael; e && count <= max_edges; e = e->prev_in_ael)
        {
          e->curr_x = TopX(*e, top_y);
          if (e->curr_x <= min_x && !e->is_near && !(e->prev_in_ael && e->prev_in_ael->is_crossed)) break;
          take(*e);
          first = e;
          is_growing = true;
        }
      }

      if (count > max_edges) break;
    }

    bool is_done = count <= max_edges;

    for (Active* e : crossed_edges_)
    {
      e->is_crossed = false;
      if (!e->is_near) continue;
      while (e->prev_in_ael && e->prev_in_ael->is_near) e = e->prev_in_ael;
      // an insertion sort: an edge intersects every edge it passes
      const size_t base = sel_order_.size();

      for (; e && e->is_near; e = e->next_in_ael)
      {
        e->is_near = false;
        if (!is_done) continue;
        size_t i = sel_order_.size();
        sel_order_.push_back(e);

        for (; i > base && sel_order_[i - 1]->curr_x > e->curr_x; --i)
        {
          AddNewIntersectNode(*sel_order_[i - 1], *e, top_y);
          sel_order_[i] = sel_order_[i - 1];
        }

        sel_order_[i] = e;
      }
    }
    if (is_done)
    {
      std::stable_sort(intersect_nodes_.begin(), intersect_nodes_.end(), IntersectListSort);
      is_done = std::adjacent_find(intersect_nodes_.begin(), intersect_nodes_.end(),
        [](const IntersectNode& a, const IntersectNode& b) { return a.pt == b.pt; }) == intersect_nodes_.end();
    }

    if (!is_done) intersect_nodes_.clear();
    return is_done;
  }


  // Orca: puts the edges ending at y in the order of the AEL, where the positions at y don't decrease.
  void ClipperBase::SortEndingEdges(const int64_t y)
  {
    if (ending_edges_.size() < 2) return;
    std::sort(ending_edges_.begin(), ending_edges_.end(),
      [](const Active* a, const Active* b) { return a->top.x < b->top.x; });

    for (size_t i = 0, j; i < ending_edges_.size(); i = j)
    {
      const int64_t x = ending_edges_[i]->top.x;
      for (j = i + 1; j < ending_edges_.size() && ending_edges_[j]->top.x == x; ++j);
      if (j == i + 1) continue;

      Active* e = ending_edges_[i];
      while (e->prev_in_ael && TopX(*e->prev_in_ael, y) == x) e = e->prev_in_ael;
      size_t k = i;

      for (; e && k < j && TopX(*e, y) == x; e = e->next_in_ael)
        if (e->top.y == y) ending_edges_[k++] = e;

      // the positions at y don't decrease along the AEL, so the edges ending at x lie side by side
      assert(k == j);
    }
  }


  void ClipperBase::DoIntersections(const int64_t top_y)
  {
    curr_x_at_top_ = false;

    // Orca: tracked meetings. Walking a few edges is cheaper than tracking them, and so is walking many edges when
    // more than one in meeting_cost of them is looked at again at each scanline. Once tracking has lost some walks, the
    // sweep walks the edges for some scanbeams, and twice as many each time.
    const int64_t edge_count = int64_t(active_count_);

    if (is_tracking_ && active_count_ < min_tracked_edges / 2)
      StopTracking();
    else if (is_tracking_ && tracking_loss_ > 2 * meeting_cost * edge_count)
    {
      StopTracking();
      tracking_loss_ = 0;
      edges_to_walk_ = beams_to_walk_ * edge_count;
      beams_to_walk_ *= 2;
    }
    else if (edges_to_walk_ > 0)
      edges_to_walk_ -= edge_count;
    else if (!is_tracking_ && active_count_ >= min_tracked_edges)
      StartTracking(top_y);

    if (is_tracking_)
    {
      tracking_loss_ += meeting_cost * int64_t(changed_edges_.size()) - edge_count;
      tracking_loss_ = std::max(tracking_loss_, int64_t(0));
      const bool is_crossed = FindCrossedEdges(top_y);
      scan_y_ = top_y;
      if (!is_crossed) return;

      if (BuildNearIntersectList(top_y))
      {
        ProcessIntersectList();
        intersect_nodes_.clear();
        return;
      }

      // The edges are walked after all, which was counted as saved. The search in vain counts as another walk.
      tracking_loss_ += 2 * edge_count;
    }
    if (BuildIntersectList(top_y))
    {
      ProcessIntersectList();
      intersect_nodes_.clear();
    }
  }

  void ClipperBase::AddNewIntersectNode(Active& e1, Active& e2, int64_t top_y)
  {
    Point64 ip;
    if (!GetLineIntersectPt(e1.bot, e1.top, e2.bot, e2.top, ip))
      ip = Point64(e1.curr_x, top_y); //parallel edges

    //rounding errors can occasionally place the calculated intersection
    //point either below or above the scanbeam, so check and correct ...
    if (ip.y > bot_y_ || ip.y < top_y)
    {
      double abs_dx1 = std::fabs(e1.dx);
      double abs_dx2 = std::fabs(e2.dx);

      if (abs_dx1 > 100 || abs_dx2 > 100)
      {
        //move onto the flatter edge, using only its part inside the scanbeam since
        //near parallel edges can meet far beyond it
        const Active& e = (abs_dx1 > abs_dx2) ? e1 : e2;
        ip = GetClosestPointOnSegment(ip, Point64(TopX(e, bot_y_), bot_y_), Point64(TopX(e, top_y), top_y));
        //the projection is rounded in double, which can overshoot with huge coordinates
        ip.y = std::clamp(ip.y, top_y, bot_y_);
      }
      else
      {
        if (ip.y < top_y) ip.y = top_y;
        else ip.y = bot_y_;
        if (abs_dx1 < abs_dx2) ip.x = TopX(e1, ip.y);
        else ip.x = TopX(e2, ip.y);
      }
    }

    intersect_nodes_.emplace_back(&e1, &e2, ip);
  }

  //Merges the sorted ranges [lo, mid) and [mid, hi) of sel_order_ in place. An edge taken from the right
  //range intersects every edge it passes, nearest first.
  inline void ClipperBase::MergeSelRange(size_t lo, size_t mid, size_t hi, const int64_t top_y)
  {
    Active** sel = sel_order_.data();

    if (sel[mid - 1]->curr_x <= sel[mid]->curr_x) return;

    while (lo < mid && mid < hi)
    {
      Active* right = sel[mid];

      if (right->curr_x < sel[lo]->curr_x)
      {
        for (size_t i = mid; i > lo; --i)
        {
          AddNewIntersectNode(*sel[i - 1], *right, top_y);
          sel[i] = sel[i - 1];
        }

        sel[lo] = right;
        ++mid;
      }

      ++lo;
    }
  }

  bool ClipperBase::BuildIntersectList(const int64_t top_y)
  {
    if (!actives_ || !actives_->next_in_ael) return false;

    //Calculate edge positions at the top of the current scanbeam, and from this
    //we will determine the intersections required to reach these new positions.
    //If the edges are still in order there are no intersections, so the sort
    //can be skipped.
    if (AdjustCurrXAndFindSelWindows(top_y))
    {
      curr_x_at_top_ = true;
      return false;
    }

    //A stable bottom-up merge sort by curr_x finds the intersections, and only edges inside a window
    //ever move. Merge blocks stay aligned to the AEL head and windows are visited left to right, which
    //keeps the full sort's node order for intersections at the same point. sel_order_ is indexed by AEL
    //position, though only the window slots are used.
    if (sel_order_.size() < sel_windows_.back().hi) sel_order_.resize(sel_windows_.back().hi);

    for (const SelWindow& w : sel_windows_)
    {
      Active* e = w.first;

      for (size_t k = w.lo; k < w.hi; ++k, e = e->next_in_ael) sel_order_[k] = e;
    }

    for (size_t half = 1; !sel_windows_.empty(); half <<= 1)
    {
      const size_t block = half << 1;
      size_t kept = 0;

      for (size_t k = 0; k < sel_windows_.size(); ++k)
      {
        const SelWindow w = sel_windows_[k];
        size_t mid = w.lo / block * block + half;

        if (mid <= w.lo) mid += block;

        for (; mid < w.hi; mid += block)
          MergeSelRange(std::max(w.lo, mid - half), mid, std::min(w.hi, mid + half), top_y);

        if (w.lo / block != (w.hi - 1) / block) sel_windows_[kept++] = w;
      }

      sel_windows_.resize(kept);
    }

    return !intersect_nodes_.empty();
  }

  void ClipperBase::ProcessIntersectList()
  {
    //We now have a list of intersections required so that edges will be
    //correctly positioned at the top of the scanbeam. However, it's important
    //that edge intersections are processed from the bottom up, but it's also
    //crucial that intersections only occur between adjacent edges.

    //First we sort so intersections proceed in a bottom up order. The sort is
    //stable because the order of intersections at the same point changes the
    //output, and std::sort would leave it to the standard library ...
    std::stable_sort(intersect_nodes_.begin(), intersect_nodes_.end(), IntersectListSort);
    //Now as we process these intersections, we must sometimes adjust the order
    //to ensure that intersecting edges are always adjacent ...

    IntersectNodeList::iterator node_iter, node_iter2;
    for (node_iter = intersect_nodes_.begin();
      node_iter != intersect_nodes_.end();  ++node_iter)
    {
      if (!EdgesAdjacentInAEL(*node_iter))
      {
        node_iter2 = node_iter + 1;
        while (!EdgesAdjacentInAEL(*node_iter2)) ++node_iter2;
        std::swap(*node_iter, *node_iter2);
      }

      IntersectNode& node = *node_iter;
#ifdef USINGZ
      collect_crossing_ops_ = zCallback_ != nullptr;
#endif
      IntersectEdges(*node.edge1, *node.edge2, node.pt);
      SwapPositionsInAEL(*node.edge1, *node.edge2);

      node.edge1->curr_x = node.pt.x;
      node.edge2->curr_x = node.pt.x;
      CheckJoinLeft(*node.edge2, node.pt, true);
      CheckJoinRight(*node.edge1, node.pt, true);
#ifdef USINGZ
      SetCrossingZ(*node.edge1, *node.edge2);
#endif
    }
  }

  void ClipperBase::SwapPositionsInAEL(Active& e1, Active& e2)
  {
    //preconditon: e1 must be immediately to the left of e2
    Active* next = e2.next_in_ael;
    if (next) next->prev_in_ael = &e1;
    Active* prev = e1.prev_in_ael;
    if (prev) prev->next_in_ael = &e2;
    e2.prev_in_ael = prev;
    e2.next_in_ael = &e1;
    e1.prev_in_ael = &e2;
    e1.next_in_ael = next;
    if (!e2.prev_in_ael) actives_ = &e2;

    MarkChanged(prev);  // Orca: tracked meetings
    MarkChanged(&e2);
    MarkChanged(&e1);
  }

  inline OutPt* GetLastOp(const Active& hot_edge)
  {
    OutRec* outrec = hot_edge.outrec;
    OutPt* result = outrec->pts;
    if (&hot_edge != outrec->front_edge)
      result = result->next;
    return result;
  }

  void ClipperBase::AddTrialHorzJoin(OutPt* op)
  {
    if (op->outrec->is_open) return;
    horz_seg_list_.emplace_back(op);
  }

  bool ClipperBase::ResetHorzDirection(const Active& horz,
    const Vertex* max_vertex, int64_t& horz_left, int64_t& horz_right)
  {
    if (horz.bot.x == horz.top.x)
    {
      //the horizontal edge is going nowhere ...
      horz_left = horz.curr_x;
      horz_right = horz.curr_x;
      Active* e = horz.next_in_ael;
      while (e && e->vertex_top != max_vertex) e = e->next_in_ael;
      return e != nullptr;
    }
    else if (horz.curr_x < horz.top.x)
    {
      horz_left = horz.curr_x;
      horz_right = horz.top.x;
      return true;
    }
    else
    {
      horz_left = horz.top.x;
      horz_right = horz.curr_x;
      return false;  // right to left
    }
  }

  void ClipperBase::DoHorizontal(Active& horz)
    /*******************************************************************************
        * Notes: Horizontal edges (HEs) at scanline intersections (ie at the top or    *
        * bottom of a scanbeam) are processed as if layered.The order in which HEs     *
        * are processed doesn't matter. HEs intersect with the bottom vertices of      *
        * other HEs[#] and with non-horizontal edges [*]. Once these intersections     *
        * are completed, intermediate HEs are 'promoted' to the next edge in their     *
        * bounds, and they in turn may be intersected[%] by other HEs.                 *
        *                                                                              *
        * eg: 3 horizontals at a scanline:    /   |                     /           /  *
        *              |                     /    |     (HE3)o ========%========== o   *
        *              o ======= o(HE2)     /     |         /         /                *
        *          o ============#=========*======*========#=========o (HE1)           *
        *         /              |        /       |       /                            *
        *******************************************************************************/
  {
    Point64 pt;
    bool horzIsOpen = IsOpen(horz);
    int64_t y = horz.bot.y;
    Vertex* vertex_max;
    if (horzIsOpen)
      vertex_max = GetCurrYMaximaVertex_Open(horz);
    else
      vertex_max = GetCurrYMaximaVertex(horz);

    //// remove 180 deg.spikes and also simplify
    //// consecutive horizontals when PreserveCollinear = true
    //if (!horzIsOpen && vertex_max != horz.vertex_top)
    //  TrimHorz(horz, PreserveCollinear);

    int64_t horz_left, horz_right;
    bool is_left_to_right =
      ResetHorzDirection(horz, vertex_max, horz_left, horz_right);

    if (IsHotEdge(horz))
    {
#ifdef USINGZ
      OutPt* op = AddOutPt(horz, Point64(horz.curr_x, y, horz.bot.z));
#else
      OutPt* op = AddOutPt(horz, Point64(horz.curr_x, y));
#endif
      AddTrialHorzJoin(op);
    }

    while (true) // loop through consec. horizontal edges
    {
      Active* e;
      if (is_left_to_right) e = horz.next_in_ael;
      else e = horz.prev_in_ael;

      while (e)
      {
        if (e->vertex_top == vertex_max)
        {
          if (IsHotEdge(horz) && IsJoined(*e))
            Split(*e, e->top);

          //if (IsHotEdge(horz) != IsHotEdge(*e))
          //    DoError(undefined_error_i);

          if (IsHotEdge(horz))
          {
            while (horz.vertex_top != vertex_max)
            {
              AddOutPt(horz, horz.top);
              UpdateEdgeIntoAEL(&horz);
            }
            if (is_left_to_right)
              AddLocalMaxPoly(horz, *e, horz.top);
            else
              AddLocalMaxPoly(*e, horz, horz.top);
          }
          DeleteFromAEL(*e);
          DeleteFromAEL(horz);
          return;
        }

        const int64_t e_x = CurrX(*e);  // Orca: tracked meetings

        //if horzEdge is a maxima, keep going until we reach
        //its maxima pair, otherwise check for break conditions
        if (vertex_max != horz.vertex_top || IsOpenEnd(horz))
        {
          //otherwise stop when 'ae' is beyond the end of the horizontal line
          if ((is_left_to_right && e_x > horz_right) ||
            (!is_left_to_right && e_x < horz_left)) break;

          if (e_x == horz.top.x && !IsHorizontal(*e))
          {
            pt = NextVertex(horz)->pt;
            if (is_left_to_right)
            {
              //with open paths we'll only break once past horz's end
              if (IsOpen(*e) && !IsSamePolyType(*e, horz) && !IsHotEdge(*e))
              {
                if (TopX(*e, pt.y) > pt.x) break;
              }
              //otherwise we'll only break when horz's outslope is greater than e's
              else if (TopX(*e, pt.y) >= pt.x) break;
            }
            else
            {
              if (IsOpen(*e) && !IsSamePolyType(*e, horz) && !IsHotEdge(*e))
              {
                if (TopX(*e, pt.y) < pt.x) break;
              }
              else if (TopX(*e, pt.y) <= pt.x) break;
            }
          }
        }

        pt = Point64(e_x, horz.bot.y);
#ifdef USINGZ
        collect_crossing_ops_ = zCallback_ != nullptr;
#endif

        if (is_left_to_right)
        {
          IntersectEdges(horz, *e, pt);
          SwapPositionsInAEL(horz, *e);
          CheckJoinLeft(*e, pt);
#ifdef USINGZ
          SetCrossingZ(horz, *e);
#endif
          horz.curr_x = e_x;
          e = horz.next_in_ael;
        }
        else
        {
          IntersectEdges(*e, horz, pt);
          SwapPositionsInAEL(*e, horz);
          CheckJoinRight(*e, pt);
#ifdef USINGZ
          SetCrossingZ(*e, horz);
#endif
          horz.curr_x = e_x;
          e = horz.prev_in_ael;
        }

        if (horz.outrec)
        {
          //nb: The outrec containing the op returned by IntersectEdges
          //above may no longer be associated with horzEdge.
          AddTrialHorzJoin(GetLastOp(horz));
        }
      }

      //check if we've finished with (consecutive) horizontals ...
      if (horzIsOpen && IsOpenEnd(horz)) // ie open at top
      {
        if (IsHotEdge(horz))
        {
          AddOutPt(horz, horz.top);
          if (IsFront(horz))
            horz.outrec->front_edge = nullptr;
          else
            horz.outrec->back_edge = nullptr;
          horz.outrec = nullptr;
        }
        DeleteFromAEL(horz);
        return;
      }
      else if (NextVertex(horz)->pt.y != horz.top.y)
        break;

      //still more horizontals in bound to process ...
      if (IsHotEdge(horz))
        AddOutPt(horz, horz.top);
      UpdateEdgeIntoAEL(&horz);

      is_left_to_right =
        ResetHorzDirection(horz, vertex_max, horz_left, horz_right);
    }

    if (IsHotEdge(horz))
    {
      OutPt* op = AddOutPt(horz, horz.top);
      AddTrialHorzJoin(op);
    }

    UpdateEdgeIntoAEL(&horz); // end of an intermediate horiz.
  }

  inline void ClipperBase::DoIntermediateVertex(Active& e)
  {
    if (IsHotEdge(e)) AddOutPt(e, e.top);
    UpdateEdgeIntoAEL(&e);
    if (IsHorizontal(e))
      PushHorz(e);  // horizontals are processed later
  }

  void ClipperBase::DoTopOfScanbeam(const int64_t y)
  {
    if (is_tracking_)  // Orca: tracked meetings
    {
      SortEndingEdges(y);

      // nothing below reorders the edges still to be visited, see the next loop
      for (Active* e : ending_edges_)
      {
        if (!e->prev_in_ael && !e->next_in_ael && e != actives_) continue;

        if (IsMaxima(*e))
          DoMaxima(*e);
        else
          DoIntermediateVertex(*e);
      }

      return;
    }

    if (curr_x_at_top_)
    {
      //On a sorted beam every curr_x is already at y and only the edges ending at y change. Nothing
      //below reorders the edges still to be visited, so visiting them in their AEL order matches the
      //walk further down.
      for (Active* e = top_edges_; e; e = e->next_at_top)
      {
        //a maxima partner deleted by an earlier DoMaxima
        if (!e->prev_in_ael && !e->next_in_ael && e != actives_) continue;

        if (IsMaxima(*e))
          DoMaxima(*e);
        else
          DoIntermediateVertex(*e);
      }

      return;
    }

    Active* e = actives_;
    while (e)
    {
      //nb: 'e' will never be horizontal here
      if (e->top.y == y)
      {
        e->curr_x = e->top.x;
        if (IsMaxima(*e))
        {
          e = DoMaxima(*e);  // TOP OF BOUND (MAXIMA)
          continue;
        }
        else
          DoIntermediateVertex(*e);
      }
      else // i.e. not the top of the edge
        e->curr_x = TopX(*e, y);

      e = e->next_in_ael;
    }
  }


  Active* ClipperBase::DoMaxima(Active& e)
  {
    Active* next_e, * prev_e, * max_pair;
    prev_e = e.prev_in_ael;
    next_e = e.next_in_ael;
    if (IsOpenEnd(e))
    {
      if (IsHotEdge(e)) AddOutPt(e, e.top);
      if (!IsHorizontal(e))
      {
        if (IsHotEdge(e))
        {
          if (IsFront(e))
            e.outrec->front_edge = nullptr;
          else
            e.outrec->back_edge = nullptr;
          e.outrec = nullptr;
        }
        DeleteFromAEL(e);
      }
      return next_e;
    }

    max_pair = GetMaximaPair(e);
    if (!max_pair) return next_e;  // eMaxPair is horizontal

    if (IsJoined(e)) Split(e, e.top);
    if (IsJoined(*max_pair)) Split(*max_pair, max_pair->top);

    //only non-horizontal maxima here.
    //process any edges between maxima pair ...
    while (next_e != max_pair)
    {
      IntersectEdges(e, *next_e, e.top);
      SwapPositionsInAEL(e, *next_e);
      next_e = e.next_in_ael;
    }

    if (IsOpen(e))
    {
      if (IsHotEdge(e))
        AddLocalMaxPoly(e, *max_pair, e.top);
      DeleteFromAEL(*max_pair);
      DeleteFromAEL(e);
      return (prev_e ? prev_e->next_in_ael : actives_);
    }

    // e.next_in_ael== max_pair ...
    if (IsHotEdge(e))
      AddLocalMaxPoly(e, *max_pair, e.top);

    DeleteFromAEL(e);
    DeleteFromAEL(*max_pair);
    return (prev_e ? prev_e->next_in_ael : actives_);
  }

  void ClipperBase::Split(Active& e, const Point64& pt)
  {
    if (e.join_with == JoinWith::Right)
    {
      e.join_with = JoinWith::NoJoin;
      e.next_in_ael->join_with = JoinWith::NoJoin;
      AddLocalMinPoly(e, *e.next_in_ael, pt, true);
    }
    else
    {
      e.join_with = JoinWith::NoJoin;
      e.prev_in_ael->join_with = JoinWith::NoJoin;
      AddLocalMinPoly(*e.prev_in_ael, e, pt, true);
    }
  }

  void ClipperBase::CheckJoinLeft(Active& e,
    const Point64& pt, bool check_curr_x)
  {
    Active* prev = e.prev_in_ael;
    if (!prev ||
      !IsHotEdge(e) || !IsHotEdge(*prev) ||
      IsHorizontal(e) || IsHorizontal(*prev) ||
      IsOpen(e) || IsOpen(*prev) ) return;
    if ((pt.y < e.top.y + 2 || pt.y < prev->top.y + 2) &&
      ((e.bot.y > pt.y) || (prev->bot.y > pt.y))) return; // avoid trivial joins

    if (check_curr_x)
    {
      if (PerpendicDistFromLineSqrd(pt, prev->bot, prev->top) > 0.25) return;
    }
    else if (CurrX(e) != CurrX(*prev)) return;  // Orca: tracked meetings
    if (!IsCollinear(e.top, pt, prev->top)) return;

    // when the region between the edges is filled, it ends at pt, and linking their ends without pt would cut it off
    if (e.outrec != prev->outrec && IsFront(*prev)) AddOutPt(e, pt);

    if (e.outrec->idx == prev->outrec->idx)
      AddLocalMaxPoly(*prev, e, pt);
    else if (e.outrec->idx < prev->outrec->idx)
      JoinOutrecPaths(e, *prev);
    else
      JoinOutrecPaths(*prev, e);
    prev->join_with = JoinWith::Right;
    e.join_with = JoinWith::Left;
  }

  void ClipperBase::CheckJoinRight(Active& e,
    const Point64& pt, bool check_curr_x)
  {
    Active* next = e.next_in_ael;
    if (!next ||
      !IsHotEdge(e) || !IsHotEdge(*next) ||
      IsHorizontal(e) || IsHorizontal(*next) ||
      IsOpen(e) || IsOpen(*next)) return;
    if ((pt.y < e.top.y +2 || pt.y < next->top.y +2) &&
      ((e.bot.y > pt.y) || (next->bot.y > pt.y))) return; // avoid trivial joins

    // Orca: cheaper test first. The distance is the costlier one, and hardly any edges are collinear.
    if (!check_curr_x && CurrX(e) != CurrX(*next)) return;  // Orca: tracked meetings
    if (!IsCollinear(e.top, pt, next->top)) return;
    if (check_curr_x && PerpendicDistFromLineSqrd(pt, next->bot, next->top) > 0.35) return;

    // when the region between the edges is filled, it ends at pt, and linking their ends without pt would cut it off
    if (e.outrec != next->outrec && IsFront(e)) AddOutPt(e, pt);

    if (e.outrec->idx == next->outrec->idx)
      AddLocalMaxPoly(e, *next, pt);
    else if (e.outrec->idx < next->outrec->idx)
      JoinOutrecPaths(e, *next);
    else
      JoinOutrecPaths(*next, e);

    e.join_with = JoinWith::Right;
    next->join_with = JoinWith::Left;
  }

  inline bool GetHorzExtendedHorzSeg(OutPt*& op, OutPt*& op2)
  {
    OutRec* outrec = GetRealOutRec(op->outrec);
    op2 = op;
    if (outrec->front_edge)
    {
      while (op->prev != outrec->pts &&
        op->prev->pt.y == op->pt.y) op = op->prev;
      while (op2 != outrec->pts &&
        op2->next->pt.y == op2->pt.y) op2 = op2->next;
      return op2 != op;
    }
    else
    {
      while (op->prev != op2 && op->prev->pt.y == op->pt.y)
        op = op->prev;
      while (op2->next != op && op2->next->pt.y == op2->pt.y)
        op2 = op2->next;
      return op2 != op && op2->next != op;
    }
  }

  bool BuildPath64(OutPt* op, bool reverse, bool isOpen, Path64& path)
  {
    if (!op || op->next == op || (!isOpen && op->next == op->prev))
      return false;

    path.resize(0);
    // counting first is cheaper than regrowing the path as it is built
    path.reserve(PointCount(op));
    Point64 lastPt;
    OutPt* op2;
    if (reverse)
    {
      lastPt = op->pt;
      op2 = op->prev;
    }
    else
    {
      op = op->next;
      lastPt = op->pt;
      op2 = op->next;
    }
    path.emplace_back(lastPt);

    while (op2 != op)
    {
      if (op2->pt != lastPt)
      {
        lastPt = op2->pt;
        path.emplace_back(lastPt);
      }
      if (reverse)
        op2 = op2->prev;
      else
        op2 = op2->next;
    }

    return true;
  }

  inline bool ClipperBase::CheckBoundsImpl(OutRec* outrec)
  {
    if (!outrec->pts) return false;
    if (!outrec->bounds.IsEmpty()) return true;
    CleanCollinear(outrec);
    if (!outrec->pts ||
      !BuildPath64(outrec->pts, reverse_solution_, false, outrec->path)){
        return false;}
    outrec->bounds = GetBounds(outrec->path);
    return true;
  }

  bool ClipperBase::CheckBounds(OutRec* outrec)
  {
    return CheckBoundsImpl(outrec);
  }

  bool ClipperBase::CheckSplitOwner(OutRec* outrec, OutRecList* splits, OutRec* skip_owner)
  {
    // nb: use indexing (not an iterator) in case 'splits' is modified inside this loop (#1029)
    for (size_t idx = 0; idx < splits->size(); ++idx)
    {
      OutRec* split = (*splits)[idx]; 
      if (!split->pts && split->splits)
      {
        if (split->recursive_split == outrec) continue;
        split->recursive_split = outrec; // emptied OutRecs can reference each other

        if (CheckSplitOwner(outrec, split->splits, skip_owner)) return true; //#942
      }

      const bool disposed = split->is_disposed;
      split = GetRealOutRec(split);

      // a disposed split leads on to its source's owner, which is no piece of the source
      if (!split || split == outrec || (disposed && split == skip_owner) || split->recursive_split == outrec) continue;
      split->recursive_split = outrec; // prevent infinite loops

      if (split->splits && CheckSplitOwner(outrec, split->splits, skip_owner))
        return true;    

      if (!CheckBoundsImpl(split) || !split->bounds.Contains(outrec->bounds) ||
        !Path2ContainsPath1Indexed(outrec->pts, split, pip_index_threshold_)) continue;
     
      if (!IsValidOwner(outrec, split)) // split is owned by outrec! (#957)
      {
        split->owner = outrec->owner;
        split->is_sweep_ring = false;
      }

      outrec->owner = split;
      return true;
      
    }
    return false;
  }

  // A vertex near the boundary can change sides after rounding
  static bool HasVertexClearlyOn(OutPt* op1, OutPt* op2, PointInPolygonResult side)
  {
    constexpr int64_t k = 2;
    OutPt* op = op1;

    do
    {
      const Point64& p = op->pt;

      if (PointInOpPolygon(p, op2) == side && PointInOpPolygon(Point64(p.x - k, p.y - k), op2) == side &&
        PointInOpPolygon(Point64(p.x + k, p.y - k), op2) == side &&
        PointInOpPolygon(Point64(p.x - k, p.y + k), op2) == side &&
        PointInOpPolygon(Point64(p.x + k, p.y + k), op2) == side) return true;

      op = op->next;
    } while (op != op1);

    return false;
  }

  // Beyond 2^44 the sweep's rounding has nested rings where they don't lie. Only edges in the ring's band can share a
  // scanline with it, so input elsewhere can't change where the sweep closes it
  bool ClipperBase::IsInputSmall(const OutRec* outrec)
  {
    constexpr int64_t limit = int64_t(1) << 44;

    if (sweep_bands_.empty())
    {
      for (const LocalMinima& lm : minima_list_)
      {
        const Vertex* v = lm.vertex;
        SweepBand band = { v->pt.y, v->pt.y, true };

        do
        {
          band.top = std::min(band.top, v->pt.y);
          band.bottom = std::max(band.bottom, v->pt.y);
          band.is_small = band.is_small && std::llabs(v->pt.x) <= limit && std::llabs(v->pt.y) <= limit;
          v = v->next;
        } while ((v->flags & VertexFlags::LocalMin) == VertexFlags::Empty);

        // the edge into the next minimum spans up to it
        band.bottom = std::max(band.bottom, v->pt.y);
        sweep_bands_.push_back(band);
      }

      std::sort(sweep_bands_.begin(), sweep_bands_.end(),
        [](const SweepBand& a, const SweepBand& b) { return a.top < b.top; });
      size_t n = 0;

      for (const SweepBand& band : sweep_bands_)
      {
        if (n && band.top <= sweep_bands_[n - 1].bottom)
        {
          sweep_bands_[n - 1].bottom = std::max(sweep_bands_[n - 1].bottom, band.bottom);
          sweep_bands_[n - 1].is_small = sweep_bands_[n - 1].is_small && band.is_small;
        }
        else
          sweep_bands_[n++] = band;
      }

      sweep_bands_.resize(n);
    }

    auto band = std::upper_bound(sweep_bands_.begin(), sweep_bands_.end(), outrec->bounds.top,
      [](int64_t y, const SweepBand& b) { return y < b.top; });
    return band != sweep_bands_.begin() && std::prev(band)->is_small;
  }

  // An unplaced sibling keeps its sweep owner, and one placed as the sweep has it holds the parent the sweep gives it,
  // so a sibling of the ring's sweep type adds no nesting level, and nor does a ring joined into its owner
  static bool IsSweepSibling(const OutRec* owner, const OutRec* outrec)
  {
    return (owner->is_sweep_ring && owner->is_sweep_outer == outrec->is_sweep_outer &&
      (!owner->polypath || owner->nests_as_sweep)) || owner->is_joined;
  }

  // At a ring's close the region right of the previous hot edge is the ring's exterior, which settles containment
  // exactly where vertex tests can't, as when the rings overlap by under a unit (#15)
  void ClipperBase::CheckSweepOwner(OutRec* outrec, OutRec* sweep_owner, PolyPath* polypath)
  {
    if (!sweep_owner->is_sweep_ring) return;

    // an owner the sweep left unowned goes to the root unchanged, so it nests as the sweep has it before it's placed
    const bool at_root = !sweep_owner->polypath && !sweep_owner->owner && CheckBoundsImpl(sweep_owner);

    if (!at_root && (!sweep_owner->polypath || !sweep_owner->nests_as_sweep)) return;

    const bool inside = sweep_owner->is_sweep_outer != outrec->is_sweep_outer;
    OutRec* expected = inside ? sweep_owner : sweep_owner->owner;

    if (outrec->owner != expected)
    {
      if ((!inside && outrec->owner != sweep_owner) || !IsInputSmall(outrec) || HasVertexClearlyOn(outrec->pts,
        sweep_owner->pts, inside ? PointInPolygonResult::IsOutside : PointInPolygonResult::IsInside)) return;

      outrec->owner = expected;

      if (expected && !expected->polypath)
        RecursiveCheckOwners(expected, polypath);
    }

    outrec->nests_as_sweep = true;
  }

  void ClipperBase::RecursiveCheckOwners(OutRec* outrec, PolyPath* polypath)
  {
    // pre-condition: outrec will have valid bounds
    // post-condition: if a valid path, outrec will have a polypath

    if (outrec->polypath || outrec->bounds.IsEmpty()) return;

    OutRec* sweep_owner = outrec->is_sweep_ring ? outrec->owner : nullptr;

    while (sweep_owner && sweep_owner->is_joined) sweep_owner = sweep_owner->owner;

    bool sweep_chain = outrec->is_sweep_ring;
    OutRec* chain_end = nullptr;
    // a disposed split leads past its source to the source's owner, which the search then skips. Once the ring lies in
    // an owner's bounds but not inside it, they may overlap by under a unit, and from there a disposed split counts as
    // before
    bool skip_disposed = true;

    // a twist's owner was checked when it was kept, and its corners on the owner's boundary leave containment ambiguous
    while (outrec->owner && !outrec->is_twist)
    {
      if (outrec->owner->splits && CheckSplitOwner(outrec, outrec->owner->splits,
        skip_disposed ? GetRealOutRec(outrec->owner->owner) : nullptr)) break;

      if (outrec->owner->pts && CheckBoundsImpl(outrec->owner) && outrec->owner->bounds.Contains(outrec->bounds))
      {
        if (Path2ContainsPath1Indexed(outrec->pts, outrec->owner, pip_index_threshold_))
        {
          chain_end = outrec->owner;
          break;
        }

        skip_disposed = false;
      }

      sweep_chain = sweep_chain && IsSweepSibling(outrec->owner, outrec);
      outrec->owner = outrec->owner->owner;
    }

    if (outrec->owner && !outrec->owner->polypath)
      RecursiveCheckOwners(outrec->owner, polypath);

    // the chain ends at the root or inside a ring of the other type, as the sweep has it if that ring nests so
    outrec->nests_as_sweep = sweep_chain && (!outrec->owner || (outrec->owner == chain_end &&
      chain_end->is_sweep_ring && chain_end->is_sweep_outer != outrec->is_sweep_outer && chain_end->nests_as_sweep));

    // past same-type siblings, the ring the climb accepts is the one the sweep puts the ring beside
    if (sweep_chain && chain_end && chain_end->is_sweep_ring && chain_end->is_sweep_outer == outrec->is_sweep_outer)
      sweep_owner = chain_end;

    if (sweep_owner)
      CheckSweepOwner(outrec, sweep_owner, polypath);

    if (outrec->owner)
      outrec->polypath = outrec->owner->polypath->AddChild(outrec->path);
    else
      outrec->polypath = polypath->AddChild(outrec->path);
  }

  void Clipper64::BuildPaths64(Paths64& solutionClosed, Paths64* solutionOpen)
  {
    solutionClosed.resize(0);
    solutionClosed.reserve(outrec_list_.size());
    if (solutionOpen)
    {
      solutionOpen->resize(0);
      solutionOpen->reserve(outrec_list_.size());
    }

    // nb: outrec_list_.size() may change in the following
    // while loop because polygons may be split during
    // calls to CleanCollinear which calls FixSelfIntersects
    for (size_t i = 0; i < outrec_list_.size(); ++i)
    {
      OutRec* outrec = outrec_list_[i];
      if (outrec->pts == nullptr) continue;

      Path64 path;
      if (solutionOpen && outrec->is_open)
      {
        if (BuildPath64(outrec->pts, reverse_solution_, true, path))
          solutionOpen->emplace_back(std::move(path));
      }
      else
      {
        // nb: CleanCollinear can add to outrec_list_
        CleanCollinear(outrec);
        //closed paths should always return a Positive orientation
        if (BuildPath64(outrec->pts, reverse_solution_, false, path))
          solutionClosed.emplace_back(std::move(path));
      }
    }
  }

  void Clipper64::BuildTree64(PolyPath64& polytree, Paths64& open_paths)
  {
    polytree.Clear();
    open_paths.resize(0);
    if (has_open_paths_)
      open_paths.reserve(outrec_list_.size());

    // outrec_list_.size() is not static here because
    // CheckBounds below can indirectly add additional
    // OutRec (via FixOutRecPts & CleanCollinear)
    for (size_t i = 0; i < outrec_list_.size(); ++i)
    {
      OutRec* outrec = outrec_list_[i];
      if (!outrec || !outrec->pts) continue;

      if (outrec->is_open)
      {
        Path64 path;
        if (BuildPath64(outrec->pts, reverse_solution_, true, path))
          open_paths.emplace_back(std::move(path));
        continue;
      }

      if (CheckBounds(outrec))
        RecursiveCheckOwners(outrec, &polytree);
    }
  }

  bool BuildPathD(OutPt* op, bool reverse, bool isOpen, PathD& path, double inv_scale)
  {
    if (!op || op->next == op || (!isOpen && op->next == op->prev))
      return false;

    path.resize(0);
    Point64 lastPt;
    OutPt* op2;
    if (reverse)
    {
      lastPt = op->pt;
      op2 = op->prev;
    }
    else
    {
      op = op->next;
      lastPt = op->pt;
      op2 = op->next;
    }
#ifdef USINGZ
    path.emplace_back(lastPt.x * inv_scale, lastPt.y * inv_scale, lastPt.z);
#else
    path.emplace_back(lastPt.x * inv_scale, lastPt.y * inv_scale);
#endif

    while (op2 != op)
    {
      if (op2->pt != lastPt)
      {
        lastPt = op2->pt;
#ifdef USINGZ
        path.emplace_back(lastPt.x * inv_scale, lastPt.y * inv_scale, lastPt.z);
#else
        path.emplace_back(lastPt.x * inv_scale, lastPt.y * inv_scale);
#endif

      }
      if (reverse)
        op2 = op2->prev;
      else
        op2 = op2->next;
    }

    // CleanCollinear judged the closed ones
    if (isOpen && path.size() == 3 && IsVerySmallTriangle(*op2)) return false;

    return true;
  }

  void ClipperD::BuildPathsD(PathsD& solutionClosed, PathsD* solutionOpen)
  {
    solutionClosed.resize(0);
    solutionClosed.reserve(outrec_list_.size());
    if (solutionOpen)
    {
      solutionOpen->resize(0);
      solutionOpen->reserve(outrec_list_.size());
    }

    // outrec_list_.size() is not static here because
    // CleanCollinear below can indirectly add additional
    // OutRec (via FixOutRecPts)
    for (std::size_t i = 0; i < outrec_list_.size(); ++i)
    {
      OutRec* outrec = outrec_list_[i];
      if (outrec->pts == nullptr) continue;

      PathD path;
      if (solutionOpen && outrec->is_open)
      {
        if (BuildPathD(outrec->pts, reverse_solution_, true, path, invScale_))
          solutionOpen->emplace_back(std::move(path));
      }
      else
      {
        CleanCollinear(outrec);
        //closed paths should always return a Positive orientation
        if (BuildPathD(outrec->pts, reverse_solution_, false, path, invScale_))
          solutionClosed.emplace_back(std::move(path));
      }
    }
  }

  void ClipperD::BuildTreeD(PolyPathD& polytree, PathsD& open_paths)
  {
    polytree.Clear();
    open_paths.resize(0);
    if (has_open_paths_)
      open_paths.reserve(outrec_list_.size());

    // outrec_list_.size() is not static here because
    // BuildPathD below can indirectly add additional OutRec //#607
    for (size_t i = 0; i < outrec_list_.size(); ++i)
    {
      OutRec* outrec = outrec_list_[i];
      if (!outrec || !outrec->pts) continue;
      if (outrec->is_open)
      {
        PathD path;
        if (BuildPathD(outrec->pts, reverse_solution_, true, path, invScale_))
          open_paths.emplace_back(std::move(path));
        continue;
      }

      if (CheckBounds(outrec))
        RecursiveCheckOwners(outrec, &polytree);
    }
  }

}  // namespace clipper2lib
