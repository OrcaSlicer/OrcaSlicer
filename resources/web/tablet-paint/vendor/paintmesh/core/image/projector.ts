export interface Vec3Like {
  x: number
  y: number
  z: number
}

export interface ImageProjectorFrame {
  center: Vec3Like
  right: Vec3Like
  up: Vec3Like
  /** Ray direction from projector/camera toward model. */
  direction: Vec3Like
  size: number
}

export interface EffectiveImageProjector {
  center: Vec3Like
  right: Vec3Like
  up: Vec3Like
  direction: Vec3Like
  width: number
  height: number
}

export interface ImageProjectorTransform {
  scale: number
  rotationDeg: number
  offsetX: number
  offsetY: number
  aspectRatio: number
}

export interface UvPoint {
  u: number
  v: number
}

export type SurfaceAnchors = [Vec3Like, Vec3Like, Vec3Like, Vec3Like]

function finite(value: number, fallback: number): number {
  return Number.isFinite(value) ? value : fallback
}

/** Resolve editable 2D values into one fixed world-space projector rectangle. */
export function effectiveImageProjector(
  projector: ImageProjectorFrame,
  transform: ImageProjectorTransform
): EffectiveImageProjector {
  const scale = Math.min(Math.max(finite(transform.scale, 1), 0.1), 8)
  const aspect = Math.min(Math.max(finite(transform.aspectRatio, 1), 0.2), 5)
  const angle = (finite(transform.rotationDeg, 0) * Math.PI) / 180
  const cos = Math.cos(angle)
  const sin = Math.sin(angle)
  const right = {
    x: projector.right.x * cos + projector.up.x * sin,
    y: projector.right.y * cos + projector.up.y * sin,
    z: projector.right.z * cos + projector.up.z * sin,
  }
  const up = {
    x: projector.up.x * cos - projector.right.x * sin,
    y: projector.up.y * cos - projector.right.y * sin,
    z: projector.up.z * cos - projector.right.z * sin,
  }
  const size = Math.max(finite(projector.size, 1), 1e-3)
  const offsetX = finite(transform.offsetX, 0) * size
  const offsetY = finite(transform.offsetY, 0) * size
  return {
    center: {
      x: projector.center.x + projector.right.x * offsetX + projector.up.x * offsetY,
      y: projector.center.y + projector.right.y * offsetX + projector.up.y * offsetY,
      z: projector.center.z + projector.right.z * offsetX + projector.up.z * offsetY,
    },
    right,
    up,
    direction: projector.direction,
    width: size * scale,
    height: size * scale / aspect,
  }
}

/** One planar UV mapping. Surface normal never changes image coordinates. */
export function imageProjectorUv(
  position: Vec3Like,
  projector: EffectiveImageProjector
): UvPoint {
  const dx = position.x - projector.center.x
  const dy = position.y - projector.center.y
  const dz = position.z - projector.center.z
  return {
    u: (dx * projector.right.x + dy * projector.right.y + dz * projector.right.z) / projector.width + 0.5,
    v: (dx * projector.up.x + dy * projector.up.y + dz * projector.up.z) / projector.height + 0.5,
  }
}

/** Distance along projector ray; smaller values are physically in front. */
export function imageProjectorDepth(
  position: Vec3Like,
  projector: Pick<EffectiveImageProjector, 'center' | 'direction'>
): number {
  const dx = position.x - projector.center.x
  const dy = position.y - projector.center.y
  const dz = position.z - projector.center.z
  const length = Math.hypot(
    projector.direction.x,
    projector.direction.y,
    projector.direction.z
  ) || 1
  return (
    dx * projector.direction.x +
    dy * projector.direction.y +
    dz * projector.direction.z
  ) / length
}

export function projectorCorners(projector: EffectiveImageProjector): [Vec3Like, Vec3Like, Vec3Like, Vec3Like] {
  const halfWidth = projector.width / 2
  const halfHeight = projector.height / 2
  const corner = (right: number, up: number): Vec3Like => ({
    x: projector.center.x + projector.right.x * halfWidth * right + projector.up.x * halfHeight * up,
    y: projector.center.y + projector.right.y * halfWidth * right + projector.up.y * halfHeight * up,
    z: projector.center.z + projector.right.z * halfWidth * right + projector.up.z * halfHeight * up,
  })
  return [corner(-1, 1), corner(1, 1), corner(1, -1), corner(-1, -1)]
}

function segmentDistance(point: Vec3Like, a: Vec3Like, b: Vec3Like): number {
  const ab = { x: b.x - a.x, y: b.y - a.y, z: b.z - a.z }
  const ap = { x: point.x - a.x, y: point.y - a.y, z: point.z - a.z }
  const length2 = ab.x * ab.x + ab.y * ab.y + ab.z * ab.z
  const t = length2 > 1e-12
    ? Math.min(1, Math.max(0, (ap.x * ab.x + ap.y * ab.y + ap.z * ab.z) / length2))
    : 0
  return Math.hypot(
    point.x - (a.x + ab.x * t),
    point.y - (a.y + ab.y * t),
    point.z - (a.z + ab.z * t)
  )
}

/** Four boundary anchors form continuous image coordinates across corners and objects. */
export function surfaceWrapUv(position: Vec3Like, anchors: SurfaceAnchors): UvPoint {
  const left = segmentDistance(position, anchors[0], anchors[3])
  const right = segmentDistance(position, anchors[1], anchors[2])
  const top = segmentDistance(position, anchors[0], anchors[1])
  const bottom = segmentDistance(position, anchors[3], anchors[2])
  return {
    u: left / Math.max(left + right, 1e-8),
    v: bottom / Math.max(top + bottom, 1e-8),
  }
}

function boundaryScore(position: Vec3Like, a: Vec3Like, b: Vec3Like, center: Vec3Like): number {
  const mid = {
    x: (a.x + b.x) * 0.5,
    y: (a.y + b.y) * 0.5,
    z: (a.z + b.z) * 0.5,
  }
  const inward = {
    x: center.x - mid.x,
    y: center.y - mid.y,
    z: center.z - mid.z,
  }
  const length = Math.hypot(inward.x, inward.y, inward.z)
  if (length < 1e-8) return 0
  return (
    (position.x - mid.x) * inward.x +
    (position.y - mid.y) * inward.y +
    (position.z - mid.z) * inward.z
  ) / length
}

function surfaceCenter(anchors: SurfaceAnchors): Vec3Like {
  return {
    x: anchors.reduce((sum, point) => sum + point.x, 0) * 0.25,
    y: anchors.reduce((sum, point) => sum + point.y, 0) * 0.25,
    z: anchors.reduce((sum, point) => sum + point.z, 0) * 0.25,
  }
}

/** True inside the four anchor boundary planes. Depth remains unbounded for projection. */
export function surfaceWrapContains(
  position: Vec3Like,
  anchors: SurfaceAnchors,
  tolerance = 1e-4
): boolean {
  const center = surfaceCenter(anchors)
  const edges = [[0, 1], [1, 2], [2, 3], [3, 0]] as const
  return edges.every(([a, b]) => boundaryScore(position, anchors[a], anchors[b], center) >= -tolerance)
}

/** Conservative triangle/anchor-prism intersection for adaptive bake pruning. */
export function surfaceWrapTriangleCouldTouch(
  triangle: readonly Vec3Like[],
  anchors: SurfaceAnchors,
  tolerance = 1e-4
): boolean {
  const center = surfaceCenter(anchors)
  const edges = [[0, 1], [1, 2], [2, 3], [3, 0]] as const
  return edges.every(([a, b]) =>
    triangle.some((point) => boundaryScore(point, anchors[a], anchors[b], center) >= -tolerance)
  )
}

/** 0 means balanced anchor field; larger values flag stretched zones. */
export function surfaceWrapDistortion(position: Vec3Like, anchors: SurfaceAnchors): number {
  const left = segmentDistance(position, anchors[0], anchors[3])
  const right = segmentDistance(position, anchors[1], anchors[2])
  const top = segmentDistance(position, anchors[0], anchors[1])
  const bottom = segmentDistance(position, anchors[3], anchors[2])
  const horizontal = left + right
  const vertical = top + bottom
  return Math.abs(horizontal - vertical) / Math.max(horizontal, vertical, 1e-8)
}
