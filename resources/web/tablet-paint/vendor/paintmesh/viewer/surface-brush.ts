import * as THREE from 'three'

export interface BrushPoint2 {
  x: number
  y: number
}

export type BrushTriangle = readonly [BrushPoint2, BrushPoint2, BrushPoint2]
export type BrushCoverage = 'outside' | 'inside' | 'boundary'

export interface SurfaceBrushFrame {
  center: THREE.Vector3
  tangent: THREE.Vector3
  bitangent: THREE.Vector3
  radius: number
}

export function pointInBrushTriangle(point: BrushPoint2, triangle: readonly BrushPoint2[]): boolean {
  const [a, b, c] = triangle
  const cross = (p1: BrushPoint2, p2: BrushPoint2, p3: BrushPoint2) =>
    (p2.x - p1.x) * (p3.y - p1.y) - (p2.y - p1.y) * (p3.x - p1.x)
  const d1 = cross(a, b, point)
  const d2 = cross(b, c, point)
  const d3 = cross(c, a, point)
  const hasNegative = d1 < 0 || d2 < 0 || d3 < 0
  const hasPositive = d1 > 0 || d2 > 0 || d3 > 0
  return !(hasNegative && hasPositive)
}

function pointSegmentDistanceSq(point: BrushPoint2, a: BrushPoint2, b: BrushPoint2): number {
  const dx = b.x - a.x
  const dy = b.y - a.y
  const len2 = dx * dx + dy * dy
  const t = len2 === 0 ? 0 : Math.min(1, Math.max(0, ((point.x - a.x) * dx + (point.y - a.y) * dy) / len2))
  const ex = a.x + dx * t - point.x
  const ey = a.y + dy * t - point.y
  return ex * ex + ey * ey
}

export function circleTriangleCoverage(
  center: BrushPoint2,
  radius: number,
  triangle: readonly BrushPoint2[]
): BrushCoverage {
  const radius2 = radius * radius
  const inside = triangle.map((point) => {
    const dx = point.x - center.x
    const dy = point.y - center.y
    return dx * dx + dy * dy <= radius2
  })
  if (inside.every(Boolean)) return 'inside'
  const intersects =
    inside.some(Boolean) ||
    pointInBrushTriangle(center, triangle) ||
    triangle.some((point, index) =>
      pointSegmentDistanceSq(center, point, triangle[(index + 1) % 3]) <= radius2
    )
  return intersects ? 'boundary' : 'outside'
}

export function maxBrushTriangleEdge(triangle: readonly BrushPoint2[]): number {
  let max = 0
  for (let i = 0; i < 3; i++) {
    const a = triangle[i]
    const b = triangle[(i + 1) % 3]
    max = Math.max(max, Math.hypot(a.x - b.x, a.y - b.y))
  }
  return max
}

/** Circular footprint measured in the tangent plane at the pointer hit. */
export function createSurfaceBrushFrame(
  center: THREE.Vector3,
  surfaceNormal: THREE.Vector3,
  radius: number
): SurfaceBrushFrame {
  const normal = surfaceNormal.clone().normalize()
  const reference = Math.abs(normal.z) < 0.9
    ? new THREE.Vector3(0, 0, 1)
    : new THREE.Vector3(0, 1, 0)
  const tangent = new THREE.Vector3().crossVectors(reference, normal).normalize()
  const bitangent = new THREE.Vector3().crossVectors(normal, tangent).normalize()
  return { center: center.clone(), tangent, bitangent, radius }
}

export function projectWorldPointToSurfaceBrush(
  point: THREE.Vector3,
  frame: SurfaceBrushFrame
): BrushPoint2 {
  const dx = point.x - frame.center.x
  const dy = point.y - frame.center.y
  const dz = point.z - frame.center.z
  return {
    x: dx * frame.tangent.x + dy * frame.tangent.y + dz * frame.tangent.z,
    y: dx * frame.bitangent.x + dy * frame.bitangent.y + dz * frame.bitangent.z,
  }
}
