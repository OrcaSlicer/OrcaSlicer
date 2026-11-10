import type { PaintState } from '../types.ts'
import {
  paintNodeFromState,
  repaintAdaptiveLeaves,
  stateFromPaintNode,
} from '../paint/adaptive.ts'
import {
  buildAdaptiveSurfaceTopology,
  buildAdjacency,
  type AdaptiveSurfaceTopology,
} from '../paint/fill.ts'
import type { AdaptiveTriangle } from '../paint/adaptive.ts'

export type RealityIssueKind =
  | 'small-detail'
  | 'triangle-speckle'
  | 'unsupported-island'
  | 'missing-color'
  | 'thin-depth'
  | 'hidden-paint'

export interface RealityMeshInput {
  meshIndex: number
  positions: Float32Array
  indices: Uint32Array
  states: readonly (PaintState | null)[]
  hiddenTriangles?: ReadonlySet<number>
}

export interface RealitySettings {
  nozzleMm: number
  layerHeightMm: number
  paletteSize: number
  paintDepthMm: number
}

export interface RealityIssue {
  kind: RealityIssueKind
  meshIndex: number
  triangles: number[]
  message: string
  severity: 'warning' | 'error'
}

export interface RealityReport {
  score: number
  issues: RealityIssue[]
  detailsBelowNozzle: number
  speckles: number
  islands: number
  hiddenPaint: number
  missingColors: number
  estimatedSwaps: number
  estimatedPurgeGrams: number
  estimatedAddedMinutes: number
  paintedTriangles: number
}

interface Component {
  slot: number
  facets: number[]
  sourceTriangles: number[]
  area: number
  min: [number, number, number]
  max: [number, number, number]
}

interface RealitySurface {
  input: RealityMeshInput
  topology: AdaptiveSurfaceTopology
}

function printSlot(slot: number): number {
  return slot <= 1 ? 1 : slot
}

function triangleArea(triangle: AdaptiveTriangle): number {
  const [a, b, c] = triangle
  const abx = b.x - a.x
  const aby = b.y - a.y
  const abz = b.z - a.z
  const acx = c.x - a.x
  const acy = c.y - a.y
  const acz = c.z - a.z
  const x = aby * acz - abz * acy
  const y = abz * acx - abx * acz
  const z = abx * acy - aby * acx
  return Math.hypot(x, y, z) / 2
}

function centroid(triangle: AdaptiveTriangle): [number, number, number] {
  return [
    (triangle[0].x + triangle[1].x + triangle[2].x) / 3,
    (triangle[0].y + triangle[1].y + triangle[2].y) / 3,
    (triangle[0].z + triangle[1].z + triangle[2].z) / 3,
  ]
}

function buildSurface(input: RealityMeshInput): RealitySurface {
  const sourceAdjacency = buildAdjacency(input.indices, Math.floor(input.positions.length / 3))
  return {
    input,
    topology: buildAdaptiveSurfaceTopology(
      input.positions,
      input.indices,
      sourceAdjacency,
      (triangle) => input.states[triangle] ?? null
    ),
  }
}

function components(surface: RealitySurface): Component[] {
  const { facets, neighbors } = surface.topology
  const seen = new Uint8Array(facets.length)
  const output: Component[] = []
  for (let start = 0; start < facets.length; start++) {
    if (seen[start]) continue
    const slot = printSlot(facets[start].slot)
    seen[start] = 1
    if (slot <= 1) continue
    const component: Component = {
      slot,
      facets: [],
      sourceTriangles: [],
      area: 0,
      min: [Infinity, Infinity, Infinity],
      max: [-Infinity, -Infinity, -Infinity],
    }
    const sourceTriangles = new Set<number>()
    const queue = [start]
    while (queue.length > 0) {
      const facetIndex = queue.pop()!
      const facet = facets[facetIndex]
      component.facets.push(facetIndex)
      sourceTriangles.add(facet.sourceTri)
      component.area += triangleArea(facet.triangle)
      const point = centroid(facet.triangle)
      for (let axis = 0; axis < 3; axis++) {
        component.min[axis] = Math.min(component.min[axis], point[axis])
        component.max[axis] = Math.max(component.max[axis], point[axis])
      }
      for (const neighbor of neighbors[facetIndex]) {
        if (seen[neighbor] || printSlot(facets[neighbor].slot) !== slot) continue
        seen[neighbor] = 1
        queue.push(neighbor)
      }
    }
    component.sourceTriangles = [...sourceTriangles]
    output.push(component)
  }
  return output
}

function estimateSwaps(surfaces: readonly RealitySurface[], layerHeightMm: number): number {
  const layers = new Map<number, Set<number>>()
  for (const surface of surfaces) {
    for (const facet of surface.topology.facets) {
      const slot = printSlot(facet.slot)
      if (slot <= 1) continue
      const layer = Math.round(centroid(facet.triangle)[2] / Math.max(layerHeightMm, 0.05))
      let colors = layers.get(layer)
      if (!colors) layers.set(layer, colors = new Set([1]))
      colors.add(slot)
    }
  }
  let swaps = 0
  for (const colors of layers.values()) swaps += Math.max(0, colors.size - 1) * 2
  return swaps
}

export function analyzePrintReality(
  meshes: readonly RealityMeshInput[],
  settings: RealitySettings
): RealityReport {
  const surfaces = meshes.map(buildSurface)
  const issues: RealityIssue[] = []
  let detailsBelowNozzle = 0
  let speckles = 0
  let islands = 0
  let hiddenPaint = 0
  let missingColors = 0
  const paintedSourceTriangles = new Set<string>()

  for (const surface of surfaces) {
    const mesh = surface.input
    for (const component of components(surface)) {
      for (const triangle of component.sourceTriangles) {
        paintedSourceTriangles.add(`${mesh.meshIndex}:${triangle}`)
      }
      const extents = component.max.map((value, axis) => value - component.min[axis])
        .filter((value) => value > 1e-4)
      const featureSize = extents.length > 0 ? Math.min(...extents) : Math.sqrt(component.area)
      if (featureSize < settings.nozzleMm) {
        detailsBelowNozzle++
        issues.push({
          kind: 'small-detail', meshIndex: mesh.meshIndex, triangles: component.sourceTriangles,
          message: `${featureSize.toFixed(2)}mm detail is below ${settings.nozzleMm.toFixed(1)}mm nozzle`,
          severity: 'warning',
        })
      }
      if (component.facets.length === 1 && component.area < settings.nozzleMm * settings.nozzleMm * 1.5) {
        speckles++
        issues.push({
          kind: 'triangle-speckle', meshIndex: mesh.meshIndex, triangles: component.sourceTriangles,
          message: 'Tiny isolated color facet', severity: 'warning',
        })
      }
      if (component.area < settings.nozzleMm * settings.nozzleMm * 1.5) {
        islands++
        issues.push({
          kind: 'unsupported-island', meshIndex: mesh.meshIndex, triangles: component.sourceTriangles,
          message: `${component.area.toFixed(2)}mm² color island may disappear`, severity: 'warning',
        })
      }
      if (component.slot > settings.paletteSize) {
        missingColors++
        issues.push({
          kind: 'missing-color', meshIndex: mesh.meshIndex, triangles: component.sourceTriangles,
          message: `Filament ${component.slot} is not configured`, severity: 'error',
        })
      }
    }
    if (mesh.hiddenTriangles) {
      const painted = new Set(
        surface.topology.facets
          .filter((facet) => printSlot(facet.slot) > 1)
          .map((facet) => facet.sourceTri)
      )
      const hidden = [...mesh.hiddenTriangles].filter((triangle) => painted.has(triangle))
      if (hidden.length > 0) {
        hiddenPaint += hidden.length
        issues.push({
          kind: 'hidden-paint', meshIndex: mesh.meshIndex, triangles: hidden,
          message: `${hidden.length} painted facets are physically hidden`, severity: 'warning',
        })
      }
    }
  }
  const paintedTriangles = paintedSourceTriangles.size
  if (paintedTriangles > 0 && settings.paintDepthMm > 0 && settings.paintDepthMm < settings.nozzleMm * 2) {
    issues.push({
      kind: 'thin-depth', meshIndex: -1, triangles: [],
      message: `${settings.paintDepthMm.toFixed(1)}mm color depth may bleed through thin walls`,
      severity: 'warning',
    })
  }
  const estimatedSwaps = estimateSwaps(surfaces, settings.layerHeightMm)
  const penalty = issues.reduce((sum, issue) => sum + (issue.severity === 'error' ? 12 : 4), 0) +
    Math.min(30, estimatedSwaps / 20)
  return {
    score: Math.max(0, Math.round(100 - penalty)), issues, detailsBelowNozzle, speckles, islands,
    hiddenPaint, missingColors, estimatedSwaps,
    estimatedPurgeGrams: Number((estimatedSwaps * 0.45).toFixed(1)),
    estimatedAddedMinutes: Number((estimatedSwaps * 0.18).toFixed(1)), paintedTriangles,
  }
}

/** Replace fragile color components with strongest adjacent color. */
export function makePrintablePaint(
  mesh: RealityMeshInput,
  settings: Pick<RealitySettings, 'nozzleMm' | 'paletteSize'>
): Map<number, PaintState | null> {
  const surface = buildSurface(mesh)
  const { facets, neighbors } = surface.topology
  const bySource = new Map<number, Map<number, Set<string>>>()

  for (const component of components(surface)) {
    const fragile = component.area < settings.nozzleMm * settings.nozzleMm * 1.5 ||
      component.slot > settings.paletteSize
    if (!fragile) continue
    const componentFacets = new Set(component.facets)
    const counts = new Map<number, number>()
    for (const facetIndex of component.facets) {
      for (const neighbor of neighbors[facetIndex]) {
        if (componentFacets.has(neighbor)) continue
        const slot = printSlot(facets[neighbor].slot)
        if (slot > settings.paletteSize) continue
        counts.set(slot, (counts.get(slot) ?? 0) + 1)
      }
    }
    const replacement = [...counts].sort((a, b) => b[1] - a[1])[0]?.[0] ?? 1
    for (const facetIndex of component.facets) {
      const facet = facets[facetIndex]
      let byReplacement = bySource.get(facet.sourceTri)
      if (!byReplacement) bySource.set(facet.sourceTri, byReplacement = new Map())
      let paths = byReplacement.get(replacement)
      if (!paths) byReplacement.set(replacement, paths = new Set())
      paths.add(facet.path.join('.'))
    }
  }

  const result = new Map<number, PaintState | null>()
  for (const [sourceTri, byReplacement] of bySource) {
    let node = paintNodeFromState(mesh.states[sourceTri] ?? null)
    for (const [replacement, paths] of byReplacement) {
      node = repaintAdaptiveLeaves(node, paths, replacement <= 1 ? 0 : replacement)
    }
    result.set(sourceTri, stateFromPaintNode(node))
  }
  return result
}
