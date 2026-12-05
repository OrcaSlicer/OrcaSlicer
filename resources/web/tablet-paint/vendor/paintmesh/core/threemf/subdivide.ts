import type { Document3MF } from '../types.ts'
import { buildGeneratedDocument, type GeneratedObject } from './skeleton.ts'

interface SubdividedMesh {
  positions: Float32Array
  indices: Uint32Array
  paintRaw: (string | null)[]
}

/**
 * One level of midpoint (Loop-connectivity, linear) subdivision: every
 * triangle splits into 4 via edge midpoints. Midpoints are shared between
 * neighboring triangles so the mesh stays watertight. Each child inherits
 * its parent's paint verbatim — for whole-triangle paint that is exact;
 * legacy sub-triangle patterns are carried as-is (their regions coarsen to
 * the child triangle, same as repainting them would).
 */
export function subdivideGeometry(
  positions: Float32Array,
  indices: Uint32Array,
  paintRaw: (string | null)[]
): SubdividedMesh {
  const triCount = indices.length / 3
  const outPositions: number[] = Array.from(positions)
  const midpoints = new Map<number, number>() // packed edge key -> new vertex index

  const midpoint = (a: number, b: number): number => {
    const lo = a < b ? a : b
    const hi = a < b ? b : a
    const key = lo * 0x8000000 + hi // safe: vertex counts stay far below 2^27
    let idx = midpoints.get(key)
    if (idx === undefined) {
      idx = outPositions.length / 3
      midpoints.set(key, idx)
      outPositions.push(
        (positions[lo * 3] + positions[hi * 3]) / 2,
        (positions[lo * 3 + 1] + positions[hi * 3 + 1]) / 2,
        (positions[lo * 3 + 2] + positions[hi * 3 + 2]) / 2
      )
    }
    return idx
  }

  const outIndices = new Uint32Array(triCount * 4 * 3)
  const outPaint: (string | null)[] = new Array(triCount * 4)
  for (let t = 0; t < triCount; t++) {
    const a = indices[t * 3]
    const b = indices[t * 3 + 1]
    const c = indices[t * 3 + 2]
    const ab = midpoint(a, b)
    const bc = midpoint(b, c)
    const ca = midpoint(c, a)
    // Winding of all 4 children matches the parent.
    const o = t * 12
    outIndices[o] = a
    outIndices[o + 1] = ab
    outIndices[o + 2] = ca
    outIndices[o + 3] = ab
    outIndices[o + 4] = b
    outIndices[o + 5] = bc
    outIndices[o + 6] = ca
    outIndices[o + 7] = bc
    outIndices[o + 8] = c
    outIndices[o + 9] = ab
    outIndices[o + 10] = bc
    outIndices[o + 11] = ca
    const paint = paintRaw[t] ?? null
    outPaint[t * 4] = paint
    outPaint[t * 4 + 1] = paint
    outPaint[t * 4 + 2] = paint
    outPaint[t * 4 + 3] = paint
  }

  return {
    positions: new Float32Array(outPositions),
    indices: outIndices,
    paintRaw: outPaint,
  }
}

/**
 * Subdivide every mesh in the document once (4x triangle count) and rebuild
 * it as a generated archive. `effectiveRaw` supplies the CURRENT paint of
 * each triangle (base file paint + session edits merged) so in-progress work
 * survives the regeneration. Instances and their transforms are preserved;
 * project_settings.config is carried over so slicer settings stick.
 */
export function subdivideDocument(
  doc: Document3MF,
  effectiveRaw: (meshIndex: number, tri: number) => string | null
): Document3MF {
  const objects: GeneratedObject[] = doc.meshes.map((mesh, meshIndex) => {
    const triCount = mesh.indices.length / 3
    const currentPaint: (string | null)[] = new Array(triCount)
    for (let t = 0; t < triCount; t++) currentPaint[t] = effectiveRaw(meshIndex, t)
    const sub = subdivideGeometry(mesh.positions, mesh.indices, currentPaint)
    return {
      name: mesh.name,
      positions: sub.positions,
      indices: sub.indices,
      paintRaw: sub.paintRaw,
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

  const carry = new Map(doc.archive)

  return buildGeneratedDocument(
    doc.fileName,
    objects,
    items,
    carry,
    doc.plates.map((plate) => ({ id: plate.id, name: plate.name }))
  )
}
