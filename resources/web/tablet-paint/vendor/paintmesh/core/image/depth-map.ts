import type { Vec3Like } from './projector.ts'

export interface ProjectorDepthMap {
  width: number
  height: number
  /** Bottom-left-origin RGBA pixels from a THREE.RGBADepthPacking target. */
  pixels: Uint8Array
  /** Column-major world-to-projector clip matrix. */
  matrix: readonly number[]
}

/** CPU equivalent of Three.js unpackRGBAToDepth(). */
export function unpackRGBADepth(pixels: Uint8Array, offset: number): number {
  return (
    pixels[offset] / 256 +
    pixels[offset + 1] / 65_536 +
    pixels[offset + 2] / 16_777_216 +
    (pixels[offset + 3] / 255) / 16_777_216
  )
}

/** Match image projector shader's first-surface depth test. */
export function depthMapPointVisible(
  map: ProjectorDepthMap,
  point: Vec3Like,
  tolerance = 0.0015
): boolean {
  if (map.width <= 0 || map.height <= 0 || map.matrix.length < 16) return true
  const m = map.matrix
  const clipX = m[0] * point.x + m[4] * point.y + m[8] * point.z + m[12]
  const clipY = m[1] * point.x + m[5] * point.y + m[9] * point.z + m[13]
  const clipZ = m[2] * point.x + m[6] * point.y + m[10] * point.z + m[14]
  const clipW = m[3] * point.x + m[7] * point.y + m[11] * point.z + m[15]
  if (!Number.isFinite(clipW) || Math.abs(clipW) < 1e-12) return true
  const u = (clipX / clipW) * 0.5 + 0.5
  const v = (clipY / clipW) * 0.5 + 0.5
  const depth = (clipZ / clipW) * 0.5 + 0.5
  if (u < 0 || u > 1 || v < 0 || v > 1 || depth < 0 || depth > 1) return true
  const x = Math.min(Math.floor(u * map.width), map.width - 1)
  const y = Math.min(Math.floor(v * map.height), map.height - 1)
  const offset = (y * map.width + x) * 4
  if (offset < 0 || offset + 3 >= map.pixels.length) return true
  return depth <= unpackRGBADepth(map.pixels, offset) + tolerance
}
