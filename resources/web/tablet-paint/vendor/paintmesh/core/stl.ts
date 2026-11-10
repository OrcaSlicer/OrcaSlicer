import { MAX_MESH_TRIANGLES, MAX_MESH_VERTICES, validateModelFileSize } from './import-limits.ts'

export interface StlGeometry {
  positions: Float32Array
  indices: Uint32Array
}

/** Parse binary or ASCII STL into deduplicated indexed geometry. */
export function parseStl(buffer: ArrayBuffer): StlGeometry {
  validateModelFileSize(buffer.byteLength)
  if (isAscii(buffer)) return parseAscii(buffer)
  return parseBinary(buffer)
}

function isAscii(buffer: ArrayBuffer): boolean {
  if (buffer.byteLength < 84) return true
  const head = new TextDecoder().decode(new Uint8Array(buffer, 0, Math.min(512, buffer.byteLength)))
  if (!head.trimStart().toLowerCase().startsWith('solid')) return false
  // Binary files may also start with "solid" — verify structure instead.
  const dv = new DataView(buffer)
  const triCount = dv.getUint32(80, true)
  if (84 + triCount * 50 === buffer.byteLength) return false
  return head.includes('facet')
}

class VertexDedup {
  positions: number[] = []
  private map = new Map<string, number>()

  index(x: number, y: number, z: number): number {
    const key = `${x},${y},${z}`
    const existing = this.map.get(key)
    if (existing !== undefined) return existing
    const idx = this.positions.length / 3
    this.positions.push(x, y, z)
    this.map.set(key, idx)
    return idx
  }
}

function parseBinary(buffer: ArrayBuffer): StlGeometry {
  if (buffer.byteLength < 84) throw new Error('STL file is too small to be valid')
  const dv = new DataView(buffer)
  const triCount = dv.getUint32(80, true)
  if (triCount > MAX_MESH_TRIANGLES) {
    throw new Error(`STL exceeds ${MAX_MESH_TRIANGLES.toLocaleString()} triangles`)
  }
  if (84 + triCount * 50 > buffer.byteLength) {
    throw new Error('Binary STL is truncated (triangle count exceeds file size)')
  }
  const dedup = new VertexDedup()
  const indices = new Uint32Array(triCount * 3)
  let offset = 84
  for (let t = 0; t < triCount; t++) {
    offset += 12 // skip facet normal
    for (let v = 0; v < 3; v++) {
      const x = dv.getFloat32(offset, true)
      const y = dv.getFloat32(offset + 4, true)
      const z = dv.getFloat32(offset + 8, true)
      if (!Number.isFinite(x) || !Number.isFinite(y) || !Number.isFinite(z)) {
        throw new Error('STL contains non-finite vertex coordinates')
      }
      offset += 12
      indices[t * 3 + v] = dedup.index(x, y, z)
      if (dedup.positions.length / 3 > MAX_MESH_VERTICES) {
        throw new Error(`STL exceeds ${MAX_MESH_VERTICES.toLocaleString()} vertices`)
      }
    }
    offset += 2 // attribute byte count
  }
  return { positions: new Float32Array(dedup.positions), indices }
}

function parseAscii(buffer: ArrayBuffer): StlGeometry {
  const text = new TextDecoder().decode(buffer)
  const dedup = new VertexDedup()
  const indices: number[] = []
  const vertexRe = /vertex\s+([-+\d.eE]+)\s+([-+\d.eE]+)\s+([-+\d.eE]+)/g
  const tri: number[] = []
  let m: RegExpExecArray | null
  while ((m = vertexRe.exec(text)) !== null) {
    // Round-trip through float32 so ASCII and binary imports dedup identically.
    const x = Math.fround(Number(m[1]))
    const y = Math.fround(Number(m[2]))
    const z = Math.fround(Number(m[3]))
    if (!Number.isFinite(x) || !Number.isFinite(y) || !Number.isFinite(z)) {
      throw new Error('STL contains non-finite vertex coordinates')
    }
    tri.push(dedup.index(x, y, z))
    if (dedup.positions.length / 3 > MAX_MESH_VERTICES) {
      throw new Error(`STL exceeds ${MAX_MESH_VERTICES.toLocaleString()} vertices`)
    }
    if (tri.length === 3) {
      if (indices.length / 3 >= MAX_MESH_TRIANGLES) {
        throw new Error(`STL exceeds ${MAX_MESH_TRIANGLES.toLocaleString()} triangles`)
      }
      indices.push(tri[0], tri[1], tri[2])
      tri.length = 0
    }
  }
  if (indices.length === 0) throw new Error('No triangles found in STL file')
  return { positions: new Float32Array(dedup.positions), indices: new Uint32Array(indices) }
}
