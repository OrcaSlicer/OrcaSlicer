import { paintNodeFromState, splitAdaptiveTriangle } from './adaptive.ts'
import type { AdaptivePaintNode, PaintState } from '../types.ts'
import type { AdaptivePoint, AdaptiveTriangle } from './adaptive.ts'

/**
 * Triangle adjacency + smart flood fill over face-normal angles.
 * All computation happens in mesh-local space (rigid instance transforms
 * do not change angles between faces).
 */

/** Per-triangle unit face normals, 3 floats per triangle. */
export function computeFaceNormals(positions: Float32Array, indices: Uint32Array): Float32Array {
  const triCount = indices.length / 3
  const normals = new Float32Array(triCount * 3)
  for (let t = 0; t < triCount; t++) {
    const a = indices[t * 3] * 3
    const b = indices[t * 3 + 1] * 3
    const c = indices[t * 3 + 2] * 3
    const abx = positions[b] - positions[a]
    const aby = positions[b + 1] - positions[a + 1]
    const abz = positions[b + 2] - positions[a + 2]
    const acx = positions[c] - positions[a]
    const acy = positions[c + 1] - positions[a + 1]
    const acz = positions[c + 2] - positions[a + 2]
    let nx = aby * acz - abz * acy
    let ny = abz * acx - abx * acz
    let nz = abx * acy - aby * acx
    const len = Math.hypot(nx, ny, nz)
    if (len > 0) {
      nx /= len
      ny /= len
      nz /= len
    }
    normals[t * 3] = nx
    normals[t * 3 + 1] = ny
    normals[t * 3 + 2] = nz
  }
  return normals
}

/**
 * Edge-adjacency: for each triangle, the triangle sharing each of its three
 * edges (v1-v2, v2-v3, v3-v1), or -1. Non-manifold extra faces are ignored.
 */
export function buildAdjacency(indices: Uint32Array, vertexCount: number): Int32Array {
  const triCount = indices.length / 3
  const adjacency = new Int32Array(triCount * 3).fill(-1)
  const useNumericKeys = vertexCount < 4_000_000
  const edgeMap = new Map<number | string, number>() // edge -> encoded tri*3+slot

  const keyFor = (a: number, b: number): number | string => {
    const lo = a < b ? a : b
    const hi = a < b ? b : a
    return useNumericKeys ? lo * 4_000_000 + hi : `${lo}_${hi}`
  }

  for (let t = 0; t < triCount; t++) {
    for (let e = 0; e < 3; e++) {
      const a = indices[t * 3 + e]
      const b = indices[t * 3 + ((e + 1) % 3)]
      const key = keyFor(a, b)
      const other = edgeMap.get(key)
      if (other === undefined) {
        edgeMap.set(key, t * 3 + e)
      } else {
        const ot = Math.floor(other / 3)
        const oe = other % 3
        if (adjacency[t * 3 + e] === -1 && adjacency[ot * 3 + oe] === -1) {
          adjacency[t * 3 + e] = ot
          adjacency[ot * 3 + oe] = t
        }
      }
    }
  }
  return adjacency
}

/**
 * Smart fill: BFS from seed crossing edges only where the angle between
 * adjacent face normals stays under maxAngleRad. An optional canEnter
 * predicate walls the fill off (e.g. at triangles painted another color),
 * enabling MS-Paint-style "outline then fill" workflows. It receives both the
 * candidate triangle and the one being crossed from, so callers can test the
 * dihedral of that single edge rather than the accumulated normal.
 */
export function floodFill(
  seed: number,
  adjacency: Int32Array,
  normals: Float32Array,
  maxAngleRad: number,
  canEnter?: (tri: number, from: number) => boolean
): number[] {
  const cosLimit = Math.cos(maxAngleRad)
  const triCount = normals.length / 3
  const visited = new Uint8Array(triCount)
  const result: number[] = []
  const queue: number[] = [seed]
  visited[seed] = 1
  while (queue.length > 0) {
    const t = queue.pop()!
    result.push(t)
    for (let e = 0; e < 3; e++) {
      const n = adjacency[t * 3 + e]
      if (n < 0 || visited[n]) continue
      const dot =
        normals[t * 3] * normals[n * 3] +
        normals[t * 3 + 1] * normals[n * 3 + 1] +
        normals[t * 3 + 2] * normals[n * 3 + 2]
      if (dot >= cosLimit && (!canEnter || canEnter(n, t))) {
        visited[n] = 1
        queue.push(n)
      }
    }
  }
  return result
}

/** Select one connected surface patch using only geometric crease boundaries. */
export function selectCreaseRegion(
  seed: number,
  adjacency: Int32Array,
  normals: Float32Array,
  thresholdDeg: number
): number[] {
  const safeThreshold = Math.min(Math.max(thresholdDeg, 0), 180)
  return floodFill(seed, adjacency, normals, (safeThreshold * Math.PI) / 180)
}

export interface FillRegionOptions {
  mode: 'segment' | 'angle'
  fillAngleDeg: number
  segmentAngleDeg: number
  seedKey: string
  paintKey(tri: number): string
}

/** Exact region shared by bucket hover preview and committed bucket fill. */
export function selectFillRegion(
  seed: number,
  adjacency: Int32Array,
  normals: Float32Array,
  options: FillRegionOptions
): number[] {
  const patchRecolor = options.seedKey !== ''
  const segment = options.mode === 'segment' && !patchRecolor
  const creaseCos = Math.cos((options.segmentAngleDeg * Math.PI) / 180)
  return floodFill(
    seed,
    adjacency,
    normals,
    segment || patchRecolor ? Math.PI : (options.fillAngleDeg * Math.PI) / 180,
    (tri, from) => {
      if (options.paintKey(tri) !== options.seedKey) return false
      if (!segment) return true
      const dot =
        normals[from * 3] * normals[tri * 3] +
        normals[from * 3 + 1] * normals[tri * 3 + 1] +
        normals[from * 3 + 2] * normals[tri * 3 + 2]
      return dot >= creaseCos
    }
  )
}

export interface AdaptiveFillFacet {
  sourceTri: number
  path: number[]
  triangle: AdaptiveTriangle
}

export interface AdaptiveFillRegion {
  facets: AdaptiveFillFacet[]
  seedPath: number[]
}

export interface AdaptiveFillOptions {
  /** Orca bucket angle between touching source facets. */
  angleDeg: number
  paintState(tri: number): PaintState | null
}

type Barycentric = readonly [number, number, number]

interface FineFacet extends AdaptiveFillFacet {
  slot: number
  stateKey: string
  barycentric: readonly [Barycentric, Barycentric, Barycentric]
}

export interface AdaptiveSurfaceFacet extends AdaptiveFillFacet {
  slot: number
}

export interface AdaptiveSurfaceTopology {
  facets: AdaptiveSurfaceFacet[]
  neighbors: number[][]
}

interface BoundaryEdge {
  facet: number
  lo: number
  hi: number
}

interface SourceTopology {
  facets: FineFacet[]
  localNeighbors: number[][]
  boundary: [BoundaryEdge[], BoundaryEdge[], BoundaryEdge[]]
}

interface FineEdge {
  a: AdaptivePoint
  b: AdaptivePoint
  facet: number
}

const ROOT_BARYCENTRIC: readonly [Barycentric, Barycentric, Barycentric] = [
  [1, 0, 0],
  [0, 1, 0],
  [0, 0, 1],
]

function midpointPoint(a: AdaptivePoint, b: AdaptivePoint): AdaptivePoint {
  return { x: (a.x + b.x) * 0.5, y: (a.y + b.y) * 0.5, z: (a.z + b.z) * 0.5 }
}

function midpointBarycentric(a: Barycentric, b: Barycentric): Barycentric {
  return [(a[0] + b[0]) * 0.5, (a[1] + b[1]) * 0.5, (a[2] + b[2]) * 0.5]
}

function splitBarycentric(
  barycentric: readonly [Barycentric, Barycentric, Barycentric]
): [
  [Barycentric, Barycentric, Barycentric],
  [Barycentric, Barycentric, Barycentric],
  [Barycentric, Barycentric, Barycentric],
  [Barycentric, Barycentric, Barycentric],
] {
  const [a, b, c] = barycentric
  const ab = midpointBarycentric(a, b)
  const bc = midpointBarycentric(b, c)
  const ca = midpointBarycentric(c, a)
  return [
    [a, ab, ca],
    [ab, b, bc],
    [bc, c, ca],
    [ab, bc, ca],
  ]
}

function sourceTriangleAt(
  sourceTri: number,
  positions: Float32Array,
  indices: Uint32Array
): AdaptiveTriangle {
  const point = (corner: number): AdaptivePoint => {
    const offset = indices[sourceTri * 3 + corner] * 3
    return { x: positions[offset], y: positions[offset + 1], z: positions[offset + 2] }
  }
  return [point(0), point(1), point(2)]
}

function pointKey(point: AdaptivePoint): string {
  // Imported STL/3MF positions are float precision. Adaptive points are exact
  // midpoint combinations; micron quantization joins the same geometric edge
  // even when source files duplicate numerically equivalent coordinates.
  return `${Math.round(point.x * 1e6)},${Math.round(point.y * 1e6)},${Math.round(point.z * 1e6)}`
}

function fineEdgeKey(a: AdaptivePoint, b: AdaptivePoint): string {
  const ka = pointKey(a)
  const kb = pointKey(b)
  return ka < kb ? `${ka}|${kb}` : `${kb}|${ka}`
}

function addUniqueNeighbor(neighbors: number[][], a: number, b: number): void {
  if (a === b) return
  if (!neighbors[a].includes(b)) neighbors[a].push(b)
  if (!neighbors[b].includes(a)) neighbors[b].push(a)
}

function pointInTriangle(point: AdaptivePoint, triangle: AdaptiveTriangle): boolean {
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

function stateKeyFor(state: PaintState | null, slot: number): string {
  return state?.kind === 'subdivided' ? `opaque:${state.raw}` : `slot:${slot}`
}

function buildSourceTopology(
  sourceTri: number,
  positions: Float32Array,
  indices: Uint32Array,
  state: PaintState | null
): SourceTopology {
  const facets: FineFacet[] = []
  const root = sourceTriangleAt(sourceTri, positions, indices)
  const tree = paintNodeFromState(state)

  const visit = (
    node: AdaptivePaintNode,
    triangle: AdaptiveTriangle,
    barycentric: readonly [Barycentric, Barycentric, Barycentric],
    path: number[]
  ): void => {
    if (node.kind === 'leaf') {
      facets.push({
        sourceTri,
        path,
        triangle,
        barycentric,
        slot: node.slot,
        stateKey: stateKeyFor(state, node.slot),
      })
      return
    }
    const triangles = splitAdaptiveTriangle(triangle)
    const barycentrics = splitBarycentric(barycentric)
    node.children.forEach((child, index) =>
      visit(child, triangles[index], barycentrics[index], [...path, index])
    )
  }
  visit(tree, root, ROOT_BARYCENTRIC, [])

  const localNeighbors = facets.map(() => [] as number[])
  const boundary: [BoundaryEdge[], BoundaryEdge[], BoundaryEdge[]] = [[], [], []]
  const edges: FineEdge[] = []
  const edgeMap = new Map<string, FineEdge[]>()
  const pointKeys = new Set<string>()

  const addEdge = (edge: FineEdge): void => {
    edges.push(edge)
    pointKeys.add(pointKey(edge.a))
    pointKeys.add(pointKey(edge.b))
    const key = fineEdgeKey(edge.a, edge.b)
    const list = edgeMap.get(key)
    if (list) list.push(edge)
    else edgeMap.set(key, [edge])
  }

  facets.forEach((facet, facetIndex) => {
    for (let side = 0; side < 3; side++) {
      const next = (side + 1) % 3
      addEdge({ a: facet.triangle[side], b: facet.triangle[next], facet: facetIndex })

      // Original source sides: 0=a→b (c=0), 1=b→c (a=0), 2=c→a (b=0).
      for (let sourceSide = 0; sourceSide < 3; sourceSide++) {
        const component = (sourceSide + 2) % 3
        if (
          Math.abs(facet.barycentric[side][component]) > 1e-9 ||
          Math.abs(facet.barycentric[next][component]) > 1e-9
        ) continue
        const tComponent = (sourceSide + 1) % 3
        let t0 = facet.barycentric[side][tComponent]
        let t1 = facet.barycentric[next][tComponent]
        const va = indices[sourceTri * 3 + sourceSide]
        const vb = indices[sourceTri * 3 + ((sourceSide + 1) % 3)]
        if (va > vb) {
          t0 = 1 - t0
          t1 = 1 - t1
        }
        boundary[sourceSide].push({ facet: facetIndex, lo: Math.min(t0, t1), hi: Math.max(t0, t1) })
        break
      }
    }
  })

  // Join equal edges first, then recursively match one coarse edge against
  // two or more midpoint descendants. Orca supports these adaptive T-joints.
  const connectAcross = (
    edge: FineEdge,
    a: AdaptivePoint,
    b: AdaptivePoint,
    depth: number,
    visited: Set<string>
  ): void => {
    const key = fineEdgeKey(a, b)
    if (visited.has(key)) return
    visited.add(key)
    const matches = (edgeMap.get(key) ?? []).filter((candidate) => candidate.facet !== edge.facet)
    if (matches.length > 0) {
      for (const match of matches) addUniqueNeighbor(localNeighbors, edge.facet, match.facet)
      return
    }
    if (depth >= 12) return
    const midpoint = midpointPoint(a, b)
    if (!pointKeys.has(pointKey(midpoint))) return
    connectAcross(edge, a, midpoint, depth + 1, visited)
    connectAcross(edge, midpoint, b, depth + 1, visited)
  }
  for (const edge of edges) connectAcross(edge, edge.a, edge.b, 0, new Set())
  for (const side of boundary) side.sort((a, b) => a.lo - b.lo || a.hi - b.hi)

  return { facets, localNeighbors, boundary }
}

/**
 * Expand every source triangle into its actual adaptive paint leaves, then
 * connect touching leaves across both local subdivisions and source edges.
 * Print analysis must use this topology: source-facet dominant colors destroy
 * brush boundaries on coarse meshes.
 */
export function buildAdaptiveSurfaceTopology(
  positions: Float32Array,
  indices: Uint32Array,
  adjacency: Int32Array,
  paintState: (triangle: number) => PaintState | null
): AdaptiveSurfaceTopology {
  const sourceCount = Math.floor(indices.length / 3)
  const sources = Array.from({ length: sourceCount }, (_, sourceTri): SourceTopology => {
    const state = paintState(sourceTri)
    if (state?.kind === 'adaptive') {
      return buildSourceTopology(sourceTri, positions, indices, state)
    }
    const slot = state?.kind === 'whole' ? state.slot : 0
    return {
      facets: [{
        sourceTri,
        path: [],
        triangle: sourceTriangleAt(sourceTri, positions, indices),
        barycentric: ROOT_BARYCENTRIC,
        slot,
        stateKey: stateKeyFor(state, slot),
      }],
      localNeighbors: [[]],
      boundary: [
        [{ facet: 0, lo: 0, hi: 1 }],
        [{ facet: 0, lo: 0, hi: 1 }],
        [{ facet: 0, lo: 0, hi: 1 }],
      ],
    }
  })
  const offsets = new Int32Array(sourceCount)
  const facets: AdaptiveSurfaceFacet[] = []

  for (let sourceTri = 0; sourceTri < sourceCount; sourceTri++) {
    offsets[sourceTri] = facets.length
    for (const facet of sources[sourceTri].facets) {
      facets.push({
        sourceTri: facet.sourceTri,
        path: facet.path,
        triangle: facet.triangle,
        slot: facet.slot,
      })
    }
  }

  const neighbors = facets.map(() => [] as number[])
  for (let sourceTri = 0; sourceTri < sourceCount; sourceTri++) {
    const source = sources[sourceTri]
    const offset = offsets[sourceTri]
    source.localNeighbors.forEach((localNeighbors, facet) => {
      for (const neighbor of localNeighbors) {
        addUniqueNeighbor(neighbors, offset + facet, offset + neighbor)
      }
    })
  }

  // Boundary intervals use canonical source-vertex direction, so differently
  // subdivided sides overlap in the same [0, 1] coordinate (adaptive T-joints).
  for (let sourceTri = 0; sourceTri < sourceCount; sourceTri++) {
    for (let side = 0; side < 3; side++) {
      const neighborTri = adjacency[sourceTri * 3 + side]
      if (neighborTri < sourceTri) continue
      if (neighborTri < 0 || neighborTri >= sourceCount) continue
      let neighborSide = -1
      for (let candidateSide = 0; candidateSide < 3; candidateSide++) {
        if (adjacency[neighborTri * 3 + candidateSide] === sourceTri) {
          neighborSide = candidateSide
          break
        }
      }
      if (neighborSide < 0) continue

      const currentEdges = sources[sourceTri].boundary[side]
      const neighborEdges = sources[neighborTri].boundary[neighborSide]
      for (const edge of currentEdges) {
        for (const candidate of neighborEdges) {
          if (candidate.lo >= edge.hi - 1e-9) break
          if (candidate.hi <= edge.lo + 1e-9) continue
          addUniqueNeighbor(
            neighbors,
            offsets[sourceTri] + edge.facet,
            offsets[neighborTri] + candidate.facet
          )
        }
      }
    }
  }

  return { facets, neighbors }
}

/**
 * Orca-style bucket selection over adaptive leaf triangles. Selection crosses
 * an edge only when touching leaves have the exact same filament state and
 * adjacent source-face normals stay inside the configured angle.
 */
export function selectAdaptiveFillRegion(
  seed: number,
  hit: AdaptivePoint,
  positions: Float32Array,
  indices: Uint32Array,
  adjacency: Int32Array,
  normals: Float32Array,
  options: AdaptiveFillOptions
): AdaptiveFillRegion {
  const topologyCache = new Map<number, SourceTopology>()
  const topology = (tri: number): SourceTopology => {
    let value = topologyCache.get(tri)
    if (!value) {
      value = buildSourceTopology(tri, positions, indices, options.paintState(tri))
      topologyCache.set(tri, value)
    }
    return value
  }

  const seedTopology = topology(seed)
  const seedFacet = seedTopology.facets.findIndex((facet) => pointInTriangle(hit, facet.triangle))
  if (seedFacet < 0) return { facets: [], seedPath: [] }
  const seedKey = seedTopology.facets[seedFacet].stateKey
  const cosLimit = Math.cos((options.angleDeg * Math.PI) / 180)
  const selected: AdaptiveFillFacet[] = []
  const visited = new Set<string>()
  const queued = new Set<string>([`${seed}:${seedFacet}`])
  const queue: Array<[number, number]> = [[seed, seedFacet]]

  const enqueue = (sourceTri: number, facet: number): void => {
    const key = `${sourceTri}:${facet}`
    if (visited.has(key) || queued.has(key)) return
    queued.add(key)
    queue.push([sourceTri, facet])
  }

  while (queue.length > 0) {
    const [sourceTri, facetIndex] = queue.pop()!
    const visitKey = `${sourceTri}:${facetIndex}`
    queued.delete(visitKey)
    if (visited.has(visitKey)) continue
    visited.add(visitKey)
    const currentTopology = topology(sourceTri)
    const facet = currentTopology.facets[facetIndex]
    if (!facet || facet.stateKey !== seedKey) continue
    selected.push({ sourceTri, path: facet.path, triangle: facet.triangle })

    for (const neighbor of currentTopology.localNeighbors[facetIndex]) {
      if (currentTopology.facets[neighbor].stateKey === seedKey) enqueue(sourceTri, neighbor)
    }

    for (let sourceSide = 0; sourceSide < 3; sourceSide++) {
      const neighborTri = adjacency[sourceTri * 3 + sourceSide]
      if (neighborTri < 0) continue
      let neighborSide = -1
      for (let side = 0; side < 3; side++) {
        if (adjacency[neighborTri * 3 + side] === sourceTri) {
          neighborSide = side
          break
        }
      }
      if (neighborSide < 0) continue
      const dot =
        normals[sourceTri * 3] * normals[neighborTri * 3] +
        normals[sourceTri * 3 + 1] * normals[neighborTri * 3 + 1] +
        normals[sourceTri * 3 + 2] * normals[neighborTri * 3 + 2]
      if (dot < cosLimit) continue

      const currentEdges = currentTopology.boundary[sourceSide].filter(
        (edge) => edge.facet === facetIndex
      )
      if (currentEdges.length === 0) continue
      const neighborTopology = topology(neighborTri)
      for (const edge of currentEdges) {
        for (const candidate of neighborTopology.boundary[neighborSide]) {
          if (candidate.lo >= edge.hi - 1e-9) break
          if (candidate.hi <= edge.lo + 1e-9) continue
          if (neighborTopology.facets[candidate.facet].stateKey === seedKey) {
            enqueue(neighborTri, candidate.facet)
          }
        }
      }
    }
  }

  return { facets: selected, seedPath: seedTopology.facets[seedFacet].path }
}
