export type SnapAxis = 'x' | 'y' | 'z'

export interface BoundsPoint { x: number; y: number; z: number }
export interface AxisAlignedBounds { min: BoundsPoint; max: BoundsPoint }
export interface ContactSnap { axis: SnapAxis; delta: number; distance: number }
export type FaceLineAnchor = 'min' | 'center' | 'max'
export interface FaceLineAxisSnap {
  axis: SnapAxis
  anchor: FaceLineAnchor
  delta: number
  distance: number
}
export interface FaceLineSnap { matches: FaceLineAxisSnap[] }

export const AUTO_CONTACT_SNAP_DISTANCE_MM = 12
export const CONTACT_OVERLAP_TOLERANCE_MM = 4
export const AUTO_FACE_LINE_SNAP_DISTANCE_MM = 6

/** Find shortest axis-only move placing one selected face on another. */
export function findContactSnap(
  selected: AxisAlignedBounds,
  others: readonly AxisAlignedBounds[],
  maxDistance: number,
  overlapTolerance = CONTACT_OVERLAP_TOLERANCE_MM
): ContactSnap | null {
  const axes: SnapAxis[] = ['x', 'y', 'z']
  let best: ContactSnap | null = null
  for (const other of others) {
    for (const axis of axes) {
      const orthogonal = axes.filter((candidate) => candidate !== axis)
      const overlaps = orthogonal.every((candidate) =>
        Math.min(selected.max[candidate], other.max[candidate]) -
          Math.max(selected.min[candidate], other.min[candidate]) >= -overlapTolerance
      )
      if (!overlaps) continue
      for (const delta of [other.max[axis] - selected.min[axis], other.min[axis] - selected.max[axis]]) {
        const distance = Math.abs(delta)
        if (distance < 1e-4 || distance > maxDistance) continue
        if (!best || distance < best.distance) best = { axis, delta, distance }
      }
    }
  }
  return best
}

function anchors(bounds: AxisAlignedBounds, axis: SnapAxis): Record<FaceLineAnchor, number> {
  return {
    min: bounds.min[axis],
    center: (bounds.min[axis] + bounds.max[axis]) / 2,
    max: bounds.max[axis],
  }
}

/** Align matching outer faces or centers on requested axes. */
export function findFaceLineSnap(
  selected: AxisAlignedBounds,
  others: readonly AxisAlignedBounds[],
  maxDistance: number,
  axes: readonly SnapAxis[] = ['x', 'y']
): FaceLineSnap | null {
  const anchorNames: FaceLineAnchor[] = ['min', 'center', 'max']
  let bestTarget: { matches: FaceLineAxisSnap[]; alignedAxes: number; totalDistance: number } | null = null
  for (const other of others) {
    const matches: FaceLineAxisSnap[] = []
    let alignedAxes = 0
    let totalDistance = 0
    for (const axis of axes) {
      const selectedAnchors = anchors(selected, axis)
      const otherAnchors = anchors(other, axis)
      let best: FaceLineAxisSnap | null = null
      for (const anchor of anchorNames) {
        const delta = otherAnchors[anchor] - selectedAnchors[anchor]
        const distance = Math.abs(delta)
        if (distance > maxDistance) continue
        if (!best || distance < best.distance) best = { axis, anchor, delta, distance }
      }
      if (!best) continue
      alignedAxes++
      totalDistance += best.distance
      if (best.distance >= 1e-4) matches.push(best)
    }
    if (matches.length === 0) continue
    if (!bestTarget || alignedAxes > bestTarget.alignedAxes ||
      (alignedAxes === bestTarget.alignedAxes && totalDistance < bestTarget.totalDistance)) {
      bestTarget = { matches, alignedAxes, totalDistance }
    }
  }
  return bestTarget ? { matches: bestTarget.matches } : null
}
