import type { AdaptivePaintNode, PaintState } from '../types.ts'

export interface AdaptivePoint {
  x: number
  y: number
  z: number
}

export type AdaptiveTriangle = readonly [AdaptivePoint, AdaptivePoint, AdaptivePoint]
export type AdaptiveCoverage = 'outside' | 'inside' | 'boundary'

export interface AdaptivePaintOptions {
  classify(triangle: AdaptiveTriangle, depth: number): AdaptiveCoverage
  /** Boundary leaves stop splitting when this returns false. */
  shouldSplit(triangle: AdaptiveTriangle, depth: number): boolean
  /** Decide whether smallest boundary leaf belongs to cursor. */
  includeTerminal(triangle: AdaptiveTriangle): boolean
  maxDepth: number
}

export interface OcclusionAwareAdaptivePaintOptions {
  occlusion: boolean
  brushCoverage(triangle: AdaptiveTriangle): AdaptiveCoverage
  shouldSplit(triangle: AdaptiveTriangle, depth: number): boolean
  includeBrushTerminal(triangle: AdaptiveTriangle): boolean
  visibilitySamples(triangle: AdaptiveTriangle): readonly boolean[]
  terminalVisible(triangle: AdaptiveTriangle): boolean
  maxDepth: number
}

function midpoint(a: AdaptivePoint, b: AdaptivePoint): AdaptivePoint {
  return { x: (a.x + b.x) * 0.5, y: (a.y + b.y) * 0.5, z: (a.z + b.z) * 0.5 }
}

/** Four full-midpoint children, winding preserved. */
export function splitAdaptiveTriangle(
  triangle: AdaptiveTriangle
): [AdaptiveTriangle, AdaptiveTriangle, AdaptiveTriangle, AdaptiveTriangle] {
  const [a, b, c] = triangle
  const ab = midpoint(a, b)
  const bc = midpoint(b, c)
  const ca = midpoint(c, a)
  return [
    [a, ab, ca],
    [ab, b, bc],
    [bc, c, ca],
    [ab, bc, ca],
  ]
}

export function paintNodeFromState(state: PaintState | null): AdaptivePaintNode {
  if (state?.kind === 'adaptive') return state.tree
  if (state?.kind === 'whole') return { kind: 'leaf', slot: state.slot }
  // Opaque imported split paint is replaced only inside touched source facets.
  return { kind: 'leaf', slot: 0 }
}

function collapseChildren(
  children: [AdaptivePaintNode, AdaptivePaintNode, AdaptivePaintNode, AdaptivePaintNode],
  original?: Extract<AdaptivePaintNode, { kind: 'split' }>
): AdaptivePaintNode {
  const first = children[0]
  if (first.kind === 'leaf' && children.every((child) => child.kind === 'leaf' && child.slot === first.slot)) {
    return first
  }
  if (original && children.every((child, index) => child === original.children[index])) return original
  return { kind: 'split', children }
}

export function stateFromPaintNode(node: AdaptivePaintNode): PaintState | null {
  // paintAdaptiveNode and mapAdaptiveSlots maintain this normalized invariant,
  // so walking the full tree again here only adds latency to every brush stamp.
  if (node.kind === 'leaf') {
    return node.slot === 0 ? null : { kind: 'whole', slot: node.slot }
  }
  return { kind: 'adaptive', tree: node }
}

/** Immutable recursive boundary paint. */
export function paintAdaptiveNode(
  node: AdaptivePaintNode,
  triangle: AdaptiveTriangle,
  slot: number,
  options: AdaptivePaintOptions,
  depth = 0
): AdaptivePaintNode {
  const coverage = options.classify(triangle, depth)
  if (coverage === 'outside') return node
  if (coverage === 'inside') {
    return node.kind === 'leaf' && node.slot === slot ? node : { kind: 'leaf', slot }
  }

  let working = node
  if (working.kind === 'leaf' && depth < options.maxDepth && options.shouldSplit(triangle, depth)) {
    // Nodes are immutable, so four untouched children can safely share leaf.
    working = { kind: 'split', children: [working, working, working, working] }
  }
  if (working.kind === 'leaf') {
    if (!options.includeTerminal(triangle) || working.slot === slot) return working
    return { kind: 'leaf', slot }
  }

  const triangles = splitAdaptiveTriangle(triangle)
  const children = working.children.map((child, index) =>
    paintAdaptiveNode(child, triangles[index], slot, options, depth + 1)
  ) as [AdaptivePaintNode, AdaptivePaintNode, AdaptivePaintNode, AdaptivePaintNode]
  return collapseChildren(children, working)
}

/** Brush paint whose final leaves must also respect cross-object visibility. */
export function paintOcclusionAwareNode(
  node: AdaptivePaintNode,
  triangle: AdaptiveTriangle,
  slot: number,
  options: OcclusionAwareAdaptivePaintOptions
): AdaptivePaintNode {
  return paintAdaptiveNode(node, triangle, slot, {
    classify: (candidate, depth) => {
      const coverage = options.brushCoverage(candidate)
      if (!options.occlusion || coverage !== 'inside') return coverage
      // A facet already at render resolution needs one first-surface query.
      // Seven-point classification cannot improve its output and is ruinous
      // on dense meshes where one brush stamp touches thousands of facets.
      if (!options.shouldSplit(candidate, depth)) {
        return options.terminalVisible(candidate) ? 'inside' : 'outside'
      }
      const samples = options.visibilitySamples(candidate)
      if (samples.length > 0 && samples.every(Boolean)) return 'inside'
      if (samples.length > 0 && samples.every((visible) => !visible)) return 'outside'
      return 'boundary'
    },
    shouldSplit: options.shouldSplit,
    includeTerminal: (candidate) =>
      options.includeBrushTerminal(candidate) &&
      (!options.occlusion || options.terminalVisible(candidate)),
    maxDepth: options.maxDepth,
  })
}

export function visitAdaptiveLeaves(
  node: AdaptivePaintNode,
  triangle: AdaptiveTriangle,
  visit: (leaf: Extract<AdaptivePaintNode, { kind: 'leaf' }>, triangle: AdaptiveTriangle) => void
): void {
  if (node.kind === 'leaf') {
    visit(node, triangle)
    return
  }
  const triangles = splitAdaptiveTriangle(triangle)
  node.children.forEach((child, index) => visitAdaptiveLeaves(child, triangles[index], visit))
}

export function mapAdaptiveSlots(
  node: AdaptivePaintNode,
  map: (slot: number) => number
): AdaptivePaintNode {
  if (node.kind === 'leaf') {
    const slot = map(node.slot)
    return slot === node.slot ? node : { kind: 'leaf', slot }
  }
  const children = node.children.map((child) => mapAdaptiveSlots(child, map)) as [
    AdaptivePaintNode,
    AdaptivePaintNode,
    AdaptivePaintNode,
    AdaptivePaintNode,
  ]
  return collapseChildren(children, node)
}

/** Recolor exact existing leaf paths, preserving every unselected subtriangle. */
export function repaintAdaptiveLeaves(
  node: AdaptivePaintNode,
  selectedPaths: ReadonlySet<string>,
  slot: number,
  path: readonly number[] = []
): AdaptivePaintNode {
  if (node.kind === 'leaf') {
    if (!selectedPaths.has(path.join('.')) || node.slot === slot) return node
    return { kind: 'leaf', slot }
  }
  const children = node.children.map((child, index) =>
    repaintAdaptiveLeaves(child, selectedPaths, slot, [...path, index])
  ) as [AdaptivePaintNode, AdaptivePaintNode, AdaptivePaintNode, AdaptivePaintNode]
  return collapseChildren(children, node)
}

export function maxAdaptiveSlot(node: AdaptivePaintNode): number {
  if (node.kind === 'leaf') return node.slot
  return Math.max(...node.children.map(maxAdaptiveSlot))
}

function pointInAdaptiveTriangle(point: AdaptivePoint, triangle: AdaptiveTriangle): boolean {
  const [a, b, c] = triangle
  const v0 = { x: b.x - a.x, y: b.y - a.y, z: b.z - a.z }
  const v1 = { x: c.x - a.x, y: c.y - a.y, z: c.z - a.z }
  const v2 = { x: point.x - a.x, y: point.y - a.y, z: point.z - a.z }
  const dot = (u: AdaptivePoint, v: AdaptivePoint) => u.x * v.x + u.y * v.y + u.z * v.z
  const d00 = dot(v0, v0)
  const d01 = dot(v0, v1)
  const d11 = dot(v1, v1)
  const d20 = dot(v2, v0)
  const d21 = dot(v2, v1)
  const denominator = d00 * d11 - d01 * d01
  if (Math.abs(denominator) < 1e-16) return false
  const v = (d11 * d20 - d01 * d21) / denominator
  const w = (d00 * d21 - d01 * d20) / denominator
  const u = 1 - v - w
  return u >= -1e-5 && v >= -1e-5 && w >= -1e-5
}

export function adaptiveSlotAtPoint(
  node: AdaptivePaintNode,
  triangle: AdaptiveTriangle,
  point: AdaptivePoint
): number | null {
  if (!pointInAdaptiveTriangle(point, triangle)) return null
  if (node.kind === 'leaf') return node.slot
  const children = splitAdaptiveTriangle(triangle)
  for (let index = 0; index < 4; index++) {
    const slot = adaptiveSlotAtPoint(node.children[index], children[index], point)
    if (slot !== null) return slot
  }
  return null
}

/** Child-index path of existing adaptive leaf under point. */
export function adaptiveLeafPathAtPoint(
  node: AdaptivePaintNode,
  triangle: AdaptiveTriangle,
  point: AdaptivePoint,
  path: readonly number[] = []
): number[] | null {
  if (!pointInAdaptiveTriangle(point, triangle)) return null
  if (node.kind === 'leaf') return [...path]
  const children = splitAdaptiveTriangle(triangle)
  for (let index = 0; index < 4; index++) {
    const leafPath = adaptiveLeafPathAtPoint(node.children[index], children[index], point, [...path, index])
    if (leafPath) return leafPath
  }
  return null
}
