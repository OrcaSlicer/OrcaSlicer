import { MeshoptSimplifier } from 'meshoptimizer/simplifier'
import type { Document3MF } from '../types.ts'
import { buildGeneratedDocument, type GeneratedObject } from '../threemf/skeleton.ts'

/** Lock only extreme foldovers; geometric error tolerance preserves normal product edges. */
export const DEFAULT_REDUCTION_SHARP_ANGLE_DEG = 120

export interface MeshReductionOptions {
  /** Requested remaining triangle fraction, 0..1. */
  targetRatio: number
  /** Maximum geometric deviation in model millimeters. */
  toleranceMm: number
  /** Vertices on creases at or above this angle stay fixed. */
  sharpAngleDeg: number
}

export interface ReducedGeometry {
  positions: Float32Array
  indices: Uint32Array
  originalTriangleCount: number
  triangleCount: number
  targetTriangleCount: number
  actualErrorMm: number
  lockedVertexCount: number
}

export interface ReducedDocument {
  document: Document3MF
  result: ReducedGeometry
}

interface WeldedGeometry {
  positions: Float32Array
  indices: Uint32Array
}

/** Exact-position weld required by meshoptimizer; degenerate faces disappear. */
function weldGeometry(positions: Float32Array, indices: Uint32Array): WeldedGeometry {
  const vertexCount = positions.length / 3
  const remap = new Uint32Array(vertexCount)
  const welded: number[] = []
  const unique = new Map<string, number>()
  for (let vertex = 0; vertex < vertexCount; vertex++) {
    const offset = vertex * 3
    const x = positions[offset]
    const y = positions[offset + 1]
    const z = positions[offset + 2]
    const key = `${x},${y},${z}`
    let next = unique.get(key)
    if (next === undefined) {
      next = welded.length / 3
      unique.set(key, next)
      welded.push(x, y, z)
    }
    remap[vertex] = next
  }

  const faces: number[] = []
  for (let index = 0; index < indices.length; index += 3) {
    const a = remap[indices[index]]
    const b = remap[indices[index + 1]]
    const c = remap[indices[index + 2]]
    if (a === b || b === c || c === a) continue
    faces.push(a, b, c)
  }
  return { positions: new Float32Array(welded), indices: new Uint32Array(faces) }
}

interface EdgeUse {
  a: number
  b: number
  count: number
  nx: number
  ny: number
  nz: number
  sharp: boolean
}

/** Lock open boundaries, non-manifold seams, and true geometric creases. */
function lockedVertices(
  positions: Float32Array,
  indices: Uint32Array,
  sharpAngleDeg: number
): Uint8Array {
  const edges = new Map<string, EdgeUse>()
  const sharpCos = Math.cos((Math.max(0, Math.min(180, sharpAngleDeg)) * Math.PI) / 180)
  for (let offset = 0; offset < indices.length; offset += 3) {
    const a = indices[offset]
    const b = indices[offset + 1]
    const c = indices[offset + 2]
    const ax = positions[a * 3]
    const ay = positions[a * 3 + 1]
    const az = positions[a * 3 + 2]
    const abx = positions[b * 3] - ax
    const aby = positions[b * 3 + 1] - ay
    const abz = positions[b * 3 + 2] - az
    const acx = positions[c * 3] - ax
    const acy = positions[c * 3 + 1] - ay
    const acz = positions[c * 3 + 2] - az
    let nx = aby * acz - abz * acy
    let ny = abz * acx - abx * acz
    let nz = abx * acy - aby * acx
    const length = Math.hypot(nx, ny, nz)
    if (length > 0) {
      nx /= length
      ny /= length
      nz /= length
    }
    for (const [u, v] of [[a, b], [b, c], [c, a]] as const) {
      const lo = Math.min(u, v)
      const hi = Math.max(u, v)
      const key = `${lo}:${hi}`
      const edge = edges.get(key)
      if (!edge) {
        edges.set(key, { a: lo, b: hi, count: 1, nx, ny, nz, sharp: false })
        continue
      }
      edge.count++
      const dot = edge.nx * nx + edge.ny * ny + edge.nz * nz
      if (dot <= sharpCos) edge.sharp = true
    }
  }

  const locked = new Uint8Array(positions.length / 3)
  for (const edge of edges.values()) {
    if (edge.count === 2 && !edge.sharp) continue
    locked[edge.a] = 1
    locked[edge.b] = 1
  }
  return locked
}

function compactGeometry(positions: Float32Array, indices: Uint32Array): WeldedGeometry {
  const compactedIndices = new Uint32Array(indices)
  const [remap, vertexCount] = MeshoptSimplifier.compactMesh(compactedIndices)
  const compactedPositions = new Float32Array(vertexCount * 3)
  for (let source = 0; source < remap.length; source++) {
    const target = remap[source]
    if (target === 0xffffffff) continue
    compactedPositions[target * 3] = positions[source * 3]
    compactedPositions[target * 3 + 1] = positions[source * 3 + 1]
    compactedPositions[target * 3 + 2] = positions[source * 3 + 2]
  }
  return { positions: compactedPositions, indices: compactedIndices }
}

export async function reduceGeometry(
  positions: Float32Array,
  indices: Uint32Array,
  options: MeshReductionOptions
): Promise<ReducedGeometry> {
  await MeshoptSimplifier.ready
  if (!MeshoptSimplifier.supported) throw new Error('Facet reduction requires WebAssembly support')

  const welded = weldGeometry(positions, indices)
  const originalTriangleCount = welded.indices.length / 3
  if (originalTriangleCount < 4) {
    return {
      ...welded,
      originalTriangleCount,
      triangleCount: originalTriangleCount,
      targetTriangleCount: originalTriangleCount,
      actualErrorMm: 0,
      lockedVertexCount: welded.positions.length / 3,
    }
  }

  const ratio = Math.max(0.02, Math.min(0.98, options.targetRatio))
  const targetTriangleCount = Math.max(4, Math.floor(originalTriangleCount * ratio))
  const targetIndexCount = targetTriangleCount * 3
  const locked = lockedVertices(welded.positions, welded.indices, options.sharpAngleDeg)
  const lockedVertexCount = locked.reduce((total, value) => total + value, 0)
  const [simplifiedIndices, actualErrorMm] = MeshoptSimplifier.simplifyWithAttributes(
    welded.indices,
    welded.positions,
    3,
    new Float32Array(welded.positions.length / 3),
    1,
    [0],
    locked,
    targetIndexCount,
    Math.max(0.001, options.toleranceMm),
    ['LockBorder', 'ErrorAbsolute']
  )
  const compacted = compactGeometry(welded.positions, simplifiedIndices)
  return {
    ...compacted,
    originalTriangleCount,
    triangleCount: compacted.indices.length / 3,
    targetTriangleCount,
    actualErrorMm,
    lockedVertexCount,
  }
}

/** Rebuild document after reducing one source mesh; selected mesh paint clears. */
export async function reduceDocument(
  doc: Document3MF,
  meshIndex: number,
  options: MeshReductionOptions,
  effectiveRaw: (meshIndex: number, tri: number) => string | null
): Promise<ReducedDocument> {
  const selected = doc.meshes[meshIndex]
  if (!selected) throw new Error('Selected part no longer exists')
  const result = await reduceGeometry(selected.positions, selected.indices, options)
  const objects: GeneratedObject[] = doc.meshes.map((mesh, index) => {
    if (index === meshIndex) {
      return {
        name: mesh.name,
        positions: result.positions,
        indices: result.indices,
        paintRaw: new Array(result.triangleCount).fill(null),
        sourceObjectId: mesh.objectId,
      }
    }
    const triangleCount = mesh.indices.length / 3
    const paintRaw = Array.from({ length: triangleCount }, (_, tri) => effectiveRaw(index, tri))
    return {
      name: mesh.name,
      positions: mesh.positions,
      indices: mesh.indices,
      paintRaw,
      sourceObjectId: mesh.objectId,
    }
  })
  const occurrences = new Map<string, number>()
  const items = doc.instances.map((instance) => {
    const sourceObjectId = instance.mesh.objectId
    const sourceInstanceId = occurrences.get(sourceObjectId) ?? 0
    occurrences.set(sourceObjectId, sourceInstanceId + 1)
    return {
      objectIndex: doc.meshes.indexOf(instance.mesh),
      matrix: instance.matrix,
      plateIndex: instance.plateIndex,
      sourceObjectId,
      sourceInstanceId,
    }
  })
  const document = buildGeneratedDocument(
    doc.fileName,
    objects,
    items,
    new Map(doc.archive),
    doc.plates.map((plate) => ({ id: plate.id, name: plate.name }))
  )
  return { document, result }
}
