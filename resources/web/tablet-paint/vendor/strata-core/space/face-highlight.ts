export interface FaceHighlightRegion {
  triangles: number[]
  fillPositions: Float32Array
  edgePositions: Float32Array
}

/**
 * Grow a coplanar hover patch from one triangle. Returned edges contain only
 * the patch perimeter, never internal triangulation.
 */
export function buildFaceHighlightRegion(
  seed: number,
  positions: Float32Array,
  indices: Uint32Array,
  adjacency: Int32Array,
  normals: Float32Array,
  maxAngleDeg = 1
): FaceHighlightRegion | null {
  const triCount = Math.floor(indices.length / 3)
  if (
    !Number.isInteger(seed) ||
    seed < 0 ||
    seed >= triCount ||
    adjacency.length < triCount * 3 ||
    normals.length < triCount * 3
  ) return null

  const nx = normals[seed * 3]
  const ny = normals[seed * 3 + 1]
  const nz = normals[seed * 3 + 2]
  if (Math.hypot(nx, ny, nz) < 1e-8) return null

  const cosLimit = Math.cos(Math.max(0, maxAngleDeg) * Math.PI / 180)
  const included = new Uint8Array(triCount)
  const triangles: number[] = []
  const queue = [seed]
  included[seed] = 1

  while (queue.length > 0) {
    const triangle = queue.pop()!
    triangles.push(triangle)
    for (let edge = 0; edge < 3; edge++) {
      const neighbor = adjacency[triangle * 3 + edge]
      if (neighbor < 0 || included[neighbor]) continue
      const dot =
        nx * normals[neighbor * 3] +
        ny * normals[neighbor * 3 + 1] +
        nz * normals[neighbor * 3 + 2]
      if (dot < cosLimit) continue
      included[neighbor] = 1
      queue.push(neighbor)
    }
  }

  const fillPositions = new Float32Array(triangles.length * 9)
  let fillOffset = 0
  const edgeValues: number[] = []
  const appendVertex = (vertex: number, target: Float32Array | number[], offset?: number): number => {
    const source = vertex * 3
    if (source + 2 >= positions.length) return offset ?? 0
    if (target instanceof Float32Array) {
      const at = offset ?? 0
      target[at] = positions[source]
      target[at + 1] = positions[source + 1]
      target[at + 2] = positions[source + 2]
      return at + 3
    }
    target.push(positions[source], positions[source + 1], positions[source + 2])
    return offset ?? 0
  }

  for (const triangle of triangles) {
    for (let corner = 0; corner < 3; corner++) {
      fillOffset = appendVertex(indices[triangle * 3 + corner], fillPositions, fillOffset)
    }
    for (let edge = 0; edge < 3; edge++) {
      const neighbor = adjacency[triangle * 3 + edge]
      if (neighbor >= 0 && included[neighbor]) continue
      appendVertex(indices[triangle * 3 + edge], edgeValues)
      appendVertex(indices[triangle * 3 + ((edge + 1) % 3)], edgeValues)
    }
  }

  return {
    triangles,
    fillPositions,
    edgePositions: new Float32Array(edgeValues),
  }
}
