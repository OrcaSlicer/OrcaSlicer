import {
  normalizeViewDirection,
  type CameraViewFrame,
  type ViewDirection,
} from './view.js'

type Vec3 = readonly [number, number, number]

export type ViewCubeFaceId = 'left' | 'right' | 'front' | 'back' | 'top' | 'bottom'
export type ViewCubeAxisId = 'x' | 'y' | 'z'

export interface ViewCubePoint {
  x: number
  y: number
  depth: number
}

export interface ViewCubeFace {
  id: ViewCubeFaceId
  label: string
  normal: ViewDirection
  points: string
  labelX: number
  labelY: number
  depth: number
}

export interface ViewCubeEdge {
  key: string
  a: ViewCubePoint
  b: ViewCubePoint
  direction: ViewDirection
  label: string
}

export interface ViewCubeCorner {
  key: string
  point: ViewCubePoint
  direction: ViewDirection
  label: string
}

export interface ViewCubeAxis {
  id: ViewCubeAxisId
  label: string
  path: string
  labelX: number
  labelY: number
}

export interface ViewCubeGeometry {
  faces: ViewCubeFace[]
  edges: ViewCubeEdge[]
  corners: ViewCubeCorner[]
  axes: ViewCubeAxis[]
}

export interface ViewCubeGeometryOptions {
  center?: readonly [number, number]
  scale?: number
  axisOrigin?: readonly [number, number]
  axisLength?: number
}

const FACE_DEFINITIONS: readonly {
  id: ViewCubeFaceId
  label: string
  normal: Vec3
  corners: readonly Vec3[]
}[] = [
  { id: 'right', label: 'Right', normal: [1, 0, 0], corners: [[1, -1, -1], [1, 1, -1], [1, 1, 1], [1, -1, 1]] },
  { id: 'left', label: 'Left', normal: [-1, 0, 0], corners: [[-1, 1, -1], [-1, -1, -1], [-1, -1, 1], [-1, 1, 1]] },
  { id: 'back', label: 'Back', normal: [0, 1, 0], corners: [[1, 1, -1], [-1, 1, -1], [-1, 1, 1], [1, 1, 1]] },
  { id: 'front', label: 'Front', normal: [0, -1, 0], corners: [[-1, -1, -1], [1, -1, -1], [1, -1, 1], [-1, -1, 1]] },
  { id: 'top', label: 'Top', normal: [0, 0, 1], corners: [[-1, -1, 1], [1, -1, 1], [1, 1, 1], [-1, 1, 1]] },
  { id: 'bottom', label: 'Bottom', normal: [0, 0, -1], corners: [[-1, 1, -1], [1, 1, -1], [1, -1, -1], [-1, -1, -1]] },
]

const dot = (a: Vec3, b: Vec3): number => a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
const cross = (a: Vec3, b: Vec3): [number, number, number] => [
  a[1] * b[2] - a[2] * b[1],
  a[2] * b[0] - a[0] * b[2],
  a[0] * b[1] - a[1] * b[0],
]

function normalizedCross(a: Vec3, b: Vec3): [number, number, number] | null {
  const result = cross(a, b)
  if (Math.hypot(...result) < 1e-8) return null
  return normalizeViewDirection(result)
}

export function viewDirectionLabel(direction: ViewDirection): string {
  const labels: string[] = []
  if (direction[2] > 0.2) labels.push('Top')
  if (direction[2] < -0.2) labels.push('Bottom')
  if (direction[1] < -0.2) labels.push('Front')
  if (direction[1] > 0.2) labels.push('Back')
  if (direction[0] < -0.2) labels.push('Left')
  if (direction[0] > 0.2) labels.push('Right')
  return `${labels.join(' ')} view`
}

/** Render-ready faces, edges, corners, and axes for a synchronized Camera View Cube. */
export function viewCubeGeometry(
  frame: CameraViewFrame,
  options: ViewCubeGeometryOptions = {}
): ViewCubeGeometry {
  const direction = normalizeViewDirection(frame.direction)
  const forward: Vec3 = [-direction[0], -direction[1], -direction[2]]
  const fallbackUp: Vec3 = Math.abs(direction[2]) > 0.9 ? [0, 1, 0] : [0, 0, 1]
  const right = normalizedCross(forward, frame.up) ?? normalizedCross(forward, fallbackUp) ?? [1, 0, 0]
  const screenUp = normalizedCross(right, forward) ?? [0, 0, 1]
  const center = options.center ?? [68, 51]
  const scale = options.scale ?? 23
  const axisOrigin = options.axisOrigin ?? [23, 88]
  const axisLength = options.axisLength ?? 29

  const project = (point: Vec3): ViewCubePoint => ({
    x: center[0] + dot(point, right) * scale,
    y: center[1] - dot(point, screenUp) * scale,
    depth: dot(point, direction),
  })
  const visibleFace = (normal: Vec3): boolean => dot(normal, direction) > 0.002

  const faces = FACE_DEFINITIONS.filter((face) => visibleFace(face.normal))
    .map<ViewCubeFace>((face) => {
      const points = face.corners.map(project)
      const label = project(face.normal)
      return {
        id: face.id,
        label: face.label,
        normal: face.normal,
        points: points.map((point) => `${point.x.toFixed(2)},${point.y.toFixed(2)}`).join(' '),
        labelX: label.x,
        labelY: label.y,
        depth: dot(face.normal, direction),
      }
    })
    .sort((a, b) => a.depth - b.depth)

  const edges: ViewCubeEdge[] = []
  for (let varying = 0; varying < 3; varying++) {
    const fixed = [0, 1, 2].filter((axis) => axis !== varying)
    for (const s0 of [-1, 1] as const) {
      for (const s1 of [-1, 1] as const) {
        const a: [number, number, number] = [0, 0, 0]
        const b: [number, number, number] = [0, 0, 0]
        a[varying] = -1
        b[varying] = 1
        a[fixed[0]] = b[fixed[0]] = s0
        a[fixed[1]] = b[fixed[1]] = s1
        const view: [number, number, number] = [0, 0, 0]
        view[fixed[0]] = s0
        view[fixed[1]] = s1
        const adjacentVisible = FACE_DEFINITIONS.some(
          (face) => visibleFace(face.normal) && dot(face.normal, view) > 0.5
        )
        if (!adjacentVisible) continue
        const viewDirection = normalizeViewDirection(view)
        edges.push({
          key: `${varying}:${s0}:${s1}`,
          a: project(a),
          b: project(b),
          direction: viewDirection,
          label: viewDirectionLabel(viewDirection),
        })
      }
    }
  }

  const corners = ([-1, 1] as const).flatMap((x) =>
    ([-1, 1] as const).flatMap((y) =>
      ([-1, 1] as const).map((z) => {
        const cornerDirection = normalizeViewDirection([x, y, z])
        return {
          key: `${x}:${y}:${z}`,
          point: project([x, y, z]),
          direction: cornerDirection,
          label: viewDirectionLabel(cornerDirection),
        }
      })
    )
  ).filter((corner) =>
    FACE_DEFINITIONS.some(
      (face) => visibleFace(face.normal) && dot(face.normal, corner.direction) > 0.3
    )
  )

  const axes = ([
    { id: 'x', label: 'X', direction: [1, 0, 0] as Vec3 },
    { id: 'y', label: 'Y', direction: [0, 1, 0] as Vec3 },
    { id: 'z', label: 'Z', direction: [0, 0, 1] as Vec3 },
  ] as const).map<ViewCubeAxis>((axis) => {
    const dx = dot(axis.direction, right) * axisLength
    const dy = -dot(axis.direction, screenUp) * axisLength
    const length = Math.hypot(dx, dy)
    const labelOffsetX = length > 2 ? (dx / length) * 6 : 4
    const labelOffsetY = length > 2 ? (dy / length) * 6 : -4
    return {
      id: axis.id,
      label: axis.label,
      path: `M${axisOrigin[0]} ${axisOrigin[1]} L${axisOrigin[0] + dx} ${axisOrigin[1] + dy}`,
      labelX: axisOrigin[0] + dx + labelOffsetX,
      labelY: axisOrigin[1] + dy + labelOffsetY,
    }
  })

  return { faces, edges, corners, axes }
}
