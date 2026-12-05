import {
  adaptiveSlotAtPoint,
  mapAdaptiveSlots,
  paintNodeFromState,
  splitAdaptiveTriangle,
  stateFromPaintNode,
  type AdaptivePoint,
  type AdaptiveTriangle,
} from '../paint/adaptive.ts'
import type { AdaptivePaintNode, PaintState } from '../types.ts'
import {
  effectiveImageProjector,
  imageProjectorUv,
  surfaceWrapContains,
  surfaceWrapTriangleCouldTouch,
  surfaceWrapUv,
  type EffectiveImageProjector,
  type ImageProjectorFrame,
} from './projector.ts'

export interface RasterImage {
  width: number
  height: number
  data: Uint8ClampedArray
}

export interface ProjectedRasterLayer {
  id: number
  image: RasterImage
  visible: boolean
  opacity: number
  repeat: boolean
  mirror: boolean
  scale: number
  rotationDeg: number
  offsetX: number
  offsetY: number
  aspectRatio: number
  projector: ImageProjectorFrame
  mapping?: 'planar' | 'surface'
  surfaceAnchors?: [AdaptivePoint, AdaptivePoint, AdaptivePoint, AdaptivePoint]
  showDistortion?: boolean
}

export interface ImageBakeMesh {
  meshIndex: number
  positions: Float32Array
  indices: Uint32Array
}

export interface ImageBakeInstance {
  meshIndex: number
  instanceIndex: number
  /** Column-major 4×4 matrix, matching THREE.Matrix4.elements. */
  matrix: readonly number[]
}

export interface ProjectedImageBakeOptions {
  meshes: readonly ImageBakeMesh[]
  instances: readonly ImageBakeInstance[]
  /** Bottom-to-top image order. */
  layers: readonly ProjectedRasterLayer[]
  palette: readonly string[]
  baseState(meshIndex: number, triangleIndex: number): PaintState | null
  isVisible?(
    layerId: number,
    instanceIndex: number,
    worldPoint: AdaptivePoint,
    projectorDirection: AdaptivePoint
  ): boolean
  /** Smallest virtual triangle edge produced for image detail. */
  targetEdgeMm?: number
  maxDepth?: number
  /** Cooperative scheduling budget, counted in image/occlusion samples. */
  yieldEverySamples?: number
  onProgress?(completedTriangles: number, totalTriangles: number): void
  yieldControl?(): Promise<void>
}

interface PreparedLayer extends ProjectedRasterLayer {
  effective: EffectiveImageProjector
}

interface Rgb {
  r: number
  g: number
  b: number
}

/** Spatial resolution used when image paint is converted to slicer facets. */
export const DEFAULT_IMAGE_TARGET_EDGE_MM = 0.4

function parseHexColor(value: string): Rgb {
  const match = /^#?([\da-f]{2})([\da-f]{2})([\da-f]{2})$/i.exec(value.trim())
  if (!match) return { r: 1, g: 1, b: 1 }
  return {
    r: Number.parseInt(match[1], 16) / 255,
    g: Number.parseInt(match[2], 16) / 255,
    b: Number.parseInt(match[3], 16) / 255,
  }
}

function transformPoint(point: AdaptivePoint, matrix: readonly number[]): AdaptivePoint {
  const x = point.x
  const y = point.y
  const z = point.z
  const w = matrix[3] * x + matrix[7] * y + matrix[11] * z + matrix[15]
  const inverseW = w && w !== 1 ? 1 / w : 1
  return {
    x: (matrix[0] * x + matrix[4] * y + matrix[8] * z + matrix[12]) * inverseW,
    y: (matrix[1] * x + matrix[5] * y + matrix[9] * z + matrix[13]) * inverseW,
    z: (matrix[2] * x + matrix[6] * y + matrix[10] * z + matrix[14]) * inverseW,
  }
}

function triangleNormal(triangle: AdaptiveTriangle): AdaptivePoint {
  const [a, b, c] = triangle
  const ab = { x: b.x - a.x, y: b.y - a.y, z: b.z - a.z }
  const ac = { x: c.x - a.x, y: c.y - a.y, z: c.z - a.z }
  const cross = {
    x: ab.y * ac.z - ab.z * ac.y,
    y: ab.z * ac.x - ab.x * ac.z,
    z: ab.x * ac.y - ab.y * ac.x,
  }
  const length = Math.hypot(cross.x, cross.y, cross.z) || 1
  return { x: cross.x / length, y: cross.y / length, z: cross.z / length }
}

function centroid(triangle: AdaptiveTriangle): AdaptivePoint {
  return {
    x: (triangle[0].x + triangle[1].x + triangle[2].x) / 3,
    y: (triangle[0].y + triangle[1].y + triangle[2].y) / 3,
    z: (triangle[0].z + triangle[1].z + triangle[2].z) / 3,
  }
}

function weightedPoint(
  triangle: AdaptiveTriangle,
  weights: readonly [number, number, number]
): AdaptivePoint {
  return {
    x: triangle[0].x * weights[0] + triangle[1].x * weights[1] + triangle[2].x * weights[2],
    y: triangle[0].y * weights[0] + triangle[1].y * weights[1] + triangle[2].y * weights[2],
    z: triangle[0].z * weights[0] + triangle[1].z * weights[1] + triangle[2].z * weights[2],
  }
}

/** Interior probes catch color and occlusion boundaries without edge ambiguity. */
const UNIFORM_PROBE_WEIGHTS: readonly [number, number, number][] = [
  [1 / 3, 1 / 3, 1 / 3],
  [0.6, 0.2, 0.2],
  [0.2, 0.6, 0.2],
  [0.2, 0.2, 0.6],
  [0.45, 0.45, 0.1],
  [0.1, 0.45, 0.45],
  [0.45, 0.1, 0.45],
]

function maxEdge(triangle: AdaptiveTriangle): number {
  const distance = (a: AdaptivePoint, b: AdaptivePoint) =>
    Math.hypot(a.x - b.x, a.y - b.y, a.z - b.z)
  return Math.max(
    distance(triangle[0], triangle[1]),
    distance(triangle[1], triangle[2]),
    distance(triangle[2], triangle[0])
  )
}

function dot(a: AdaptivePoint, b: AdaptivePoint): number {
  return a.x * b.x + a.y * b.y + a.z * b.z
}

function wrappedCoordinate(value: number, mirrored: boolean): number {
  const tile = Math.floor(value)
  const fraction = value - tile
  return mirrored && Math.abs(tile) % 2 === 1 ? 1 - fraction : fraction
}

function pixel(image: RasterImage, x: number, y: number): [number, number, number, number] {
  const px = Math.max(0, Math.min(image.width - 1, x))
  const py = Math.max(0, Math.min(image.height - 1, y))
  const offset = (py * image.width + px) * 4
  return [
    image.data[offset] / 255,
    image.data[offset + 1] / 255,
    image.data[offset + 2] / 255,
    image.data[offset + 3] / 255,
  ]
}

/** Bilinear sample matching THREE.TextureLoader's vertically-flipped image UV. */
function sampleRaster(image: RasterImage, u: number, v: number): [number, number, number, number] {
  const x = u * Math.max(image.width - 1, 0)
  const y = (1 - v) * Math.max(image.height - 1, 0)
  const x0 = Math.floor(x)
  const y0 = Math.floor(y)
  const x1 = Math.min(x0 + 1, image.width - 1)
  const y1 = Math.min(y0 + 1, image.height - 1)
  const tx = x - x0
  const ty = y - y0
  const a = pixel(image, x0, y0)
  const b = pixel(image, x1, y0)
  const c = pixel(image, x0, y1)
  const d = pixel(image, x1, y1)
  return a.map((value, channel) => {
    const top = value * (1 - tx) + b[channel] * tx
    const bottom = c[channel] * (1 - tx) + d[channel] * tx
    return top * (1 - ty) + bottom * ty
  }) as [number, number, number, number]
}

function nearestPaletteSlot(color: Rgb, palette: readonly Rgb[]): number {
  let best = 0
  let bestDistance = Infinity
  for (let index = 0; index < palette.length; index++) {
    const candidate = palette[index]
    const distance =
      (color.r - candidate.r) ** 2 +
      (color.g - candidate.g) ** 2 +
      (color.b - candidate.b) ** 2
    if (distance >= bestDistance) continue
    bestDistance = distance
    best = index
  }
  return best + 1
}

function layerCouldTouchTriangle(layer: PreparedLayer, triangle: AdaptiveTriangle, normal: AdaptivePoint): boolean {
  const direction = layer.effective.direction
  const facing = -dot(normal, direction)
  const surface = layer.mapping === 'surface' && layer.surfaceAnchors?.length === 4
  if (!surface && facing <= 0 && !layer.mirror) return false
  if (layer.repeat) return true
  if (surface && !surfaceWrapTriangleCouldTouch(triangle, layer.surfaceAnchors!)) return false
  const uvs = triangle.map((point) => {
    const uv = surface
      ? surfaceWrapUv(point, layer.surfaceAnchors!)
      : imageProjectorUv(point, layer.effective)
    return !surface && facing <= 0 ? { u: 1 - uv.u, v: uv.v } : uv
  })
  const minU = Math.min(...uvs.map((uv) => uv.u))
  const maxU = Math.max(...uvs.map((uv) => uv.u))
  const minV = Math.min(...uvs.map((uv) => uv.v))
  const maxV = Math.max(...uvs.map((uv) => uv.v))
  return maxU >= 0 && minU <= 1 && maxV >= 0 && minV <= 1
}

function collapse(
  original: AdaptivePaintNode,
  children: [AdaptivePaintNode, AdaptivePaintNode, AdaptivePaintNode, AdaptivePaintNode]
): AdaptivePaintNode {
  if (original.kind === 'leaf' && children.every((child) => child === original)) return original
  if (original.kind === 'split' && children.every((child, index) => child === original.children[index])) {
    return original
  }
  const first = children[0]
  if (first.kind === 'leaf' && children.every((child) => child.kind === 'leaf' && child.slot === first.slot)) {
    return first
  }
  return { kind: 'split', children }
}

/**
 * Rasterize planar image layers into Orca-compatible adaptive triangle paint.
 * Image RGB is quantized to nearest configured filament; transparent pixels
 * preserve brush paint underneath.
 */
export async function bakeProjectedImagePaint(
  options: ProjectedImageBakeOptions
): Promise<Map<number, Map<number, PaintState | null>>> {
  const layers = options.layers
    .filter((layer) => layer.visible && layer.opacity > 0 && layer.image.width > 0 && layer.image.height > 0)
    .map((layer) => ({ ...layer, effective: effectiveImageProjector(layer.projector, layer) }))
  const palette = options.palette.slice(0, 32).map(parseHexColor)
  const result = new Map<number, Map<number, PaintState | null>>()
  if (layers.length === 0 || palette.length === 0) return result

  const targetEdgeMm = Math.max(0.25, options.targetEdgeMm ?? DEFAULT_IMAGE_TARGET_EDGE_MM)
  const maxDepth = Math.max(0, Math.min(8, Math.trunc(options.maxDepth ?? 8)))
  const uniformProbeEdgeMm = targetEdgeMm * 8
  const yieldEverySamples = Math.max(16, Math.trunc(options.yieldEverySamples ?? 2_048))
  const instanceByMesh = new Map<number, ImageBakeInstance>()
  for (const instance of options.instances) {
    if (!instanceByMesh.has(instance.meshIndex)) instanceByMesh.set(instance.meshIndex, instance)
  }
  const totalTriangles = options.meshes.reduce((sum, mesh) => sum + mesh.indices.length / 3, 0)
  let completedTriangles = 0
  let samplesSinceYield = 0
  let trianglesSinceYield = 0

  const yieldIfNeeded = async (force = false): Promise<void> => {
    if (!force && samplesSinceYield < yieldEverySamples) return
    options.onProgress?.(completedTriangles, totalTriangles)
    if (options.yieldControl) await options.yieldControl()
    samplesSinceYield = 0
    trianglesSinceYield = 0
  }

  const compositeAt = (
    localPoint: AdaptivePoint,
    worldPoint: AdaptivePoint,
    normal: AdaptivePoint,
    baseNode: AdaptivePaintNode,
    localTriangle: AdaptiveTriangle,
    instance: ImageBakeInstance
  ): { applied: boolean; slot: number; baseSlot: number } => {
    const rawBaseSlot = adaptiveSlotAtPoint(baseNode, localTriangle, localPoint) ?? 0
    const baseSlot = rawBaseSlot > 0 && rawBaseSlot <= palette.length ? rawBaseSlot : 1
    let color = { ...palette[baseSlot - 1] }
    let applied = false
    for (const layer of layers) {
      const direction = layer.effective.direction
      const facing = -dot(normal, direction)
      const surface = layer.mapping === 'surface' && layer.surfaceAnchors?.length === 4
      if (!surface && facing <= 0 && !layer.mirror) continue
      if (surface && !layer.repeat && !surfaceWrapContains(worldPoint, layer.surfaceAnchors!)) continue
      let { u, v } = surface
        ? surfaceWrapUv(worldPoint, layer.surfaceAnchors!)
        : imageProjectorUv(worldPoint, layer.effective)
      if (!surface && facing <= 0) u = 1 - u
      if (!layer.repeat && (u < 0 || u > 1 || v < 0 || v > 1)) continue
      if (layer.repeat) {
        u = wrappedCoordinate(u, layer.mirror)
        v = wrappedCoordinate(v, layer.mirror)
      }
      if (options.isVisible && !options.isVisible(
        layer.id,
        instance.instanceIndex,
        worldPoint,
        direction
      )) continue
      const sample = sampleRaster(layer.image, u, v)
      const alpha = Math.min(Math.max(sample[3] * layer.opacity, 0), 1)
      if (alpha < 0.01) continue
      color = {
        r: sample[0] * alpha + color.r * (1 - alpha),
        g: sample[1] * alpha + color.g * (1 - alpha),
        b: sample[2] * alpha + color.b * (1 - alpha),
      }
      applied = true
    }
    return { applied, slot: nearestPaletteSlot(color, palette), baseSlot }
  }

  for (const mesh of options.meshes) {
    const instance = instanceByMesh.get(mesh.meshIndex)
    if (!instance) {
      completedTriangles += mesh.indices.length / 3
      continue
    }
    const meshEdits = new Map<number, PaintState | null>()
    const point = (vertexIndex: number): AdaptivePoint => {
      const offset = vertexIndex * 3
      return {
        x: mesh.positions[offset],
        y: mesh.positions[offset + 1],
        z: mesh.positions[offset + 2],
      }
    }

    for (let triangleIndex = 0; triangleIndex < mesh.indices.length / 3; triangleIndex++) {
      const sourceTriangle: AdaptiveTriangle = [
        point(mesh.indices[triangleIndex * 3]),
        point(mesh.indices[triangleIndex * 3 + 1]),
        point(mesh.indices[triangleIndex * 3 + 2]),
      ]
      const worldTriangle = sourceTriangle.map((candidate) =>
        transformPoint(candidate, instance.matrix)
      ) as [AdaptivePoint, AdaptivePoint, AdaptivePoint]
      const normal = triangleNormal(worldTriangle)
      const baseState = options.baseState(mesh.meshIndex, triangleIndex)
      const baseNode = paintNodeFromState(baseState)

      const bakeNode = async (
        node: AdaptivePaintNode,
        localTriangle: AdaptiveTriangle,
        projectedTriangle: AdaptiveTriangle,
        depth: number
      ): Promise<AdaptivePaintNode> => {
        if (!layers.some((layer) => layerCouldTouchTriangle(layer, projectedTriangle, normal))) return node
        if (depth >= maxDepth || maxEdge(projectedTriangle) <= targetEdgeMm) {
          const localCenter = centroid(localTriangle)
          const worldCenter = centroid(projectedTriangle)
          const sample = compositeAt(localCenter, worldCenter, normal, node, localTriangle, instance)
          samplesSinceYield++
          await yieldIfNeeded()
          if (!sample.applied || sample.slot === sample.baseSlot) return node
          return { kind: 'leaf', slot: sample.slot }
        }

        // Large source facets get one guaranteed split. After that, collapse
        // regions whose image composite and visibility agree at seven probes.
        // Detailed work stays concentrated around image/occlusion boundaries.
        if (depth > 0 && maxEdge(projectedTriangle) <= uniformProbeEdgeMm) {
          const probes = UNIFORM_PROBE_WEIGHTS.map((weights) => compositeAt(
            weightedPoint(localTriangle, weights),
            weightedPoint(projectedTriangle, weights),
            normal,
            node,
            localTriangle,
            instance
          ))
          samplesSinceYield += probes.length
          await yieldIfNeeded()
          const first = probes[0]
          if (probes.every((sample) => !sample.applied)) return node
          if (first.applied && probes.every((sample) => sample.applied && sample.slot === first.slot)) {
            if (node.kind === 'leaf' && node.slot === first.slot) return node
            return { kind: 'leaf', slot: first.slot }
          }
        }

        const localChildren = splitAdaptiveTriangle(localTriangle)
        const worldChildren = splitAdaptiveTriangle(projectedTriangle)
        const baseChildren = node.kind === 'split'
          ? node.children
          : [node, node, node, node] as [AdaptivePaintNode, AdaptivePaintNode, AdaptivePaintNode, AdaptivePaintNode]
        const children: AdaptivePaintNode[] = []
        for (let index = 0; index < 4; index++) {
          children.push(await bakeNode(
            baseChildren[index],
            localChildren[index],
            worldChildren[index],
            depth + 1
          ))
        }
        return collapse(node, children as [
          AdaptivePaintNode,
          AdaptivePaintNode,
          AdaptivePaintNode,
          AdaptivePaintNode,
        ])
      }

      const baked = await bakeNode(baseNode, sourceTriangle, worldTriangle, 0)
      if (baked !== baseNode) {
        // Slot 0 means "no annotation" in Orca and relies on object defaults.
        // Once an image creates a split tree, materialize untouched leaves as
        // filament 1 so image/background boundaries cannot become sparse gaps.
        const explicit = mapAdaptiveSlots(baked, (slot) => slot === 0 ? 1 : slot)
        meshEdits.set(triangleIndex, stateFromPaintNode(explicit))
      }
      completedTriangles++
      trianglesSinceYield++
      if (trianglesSinceYield >= 500) await yieldIfNeeded(true)
    }
    if (meshEdits.size > 0) result.set(mesh.meshIndex, meshEdits)
  }
  options.onProgress?.(totalTriangles, totalTriangles)
  return result
}
