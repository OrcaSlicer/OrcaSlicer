import { documentFromGeometry } from './threemf/skeleton.ts'
import type { Document3MF } from './types.ts'

/** A small cup with a flat base, 2 mm walls and a chamfered rim. */
export function exampleCup(): Document3MF {
  const segments = 48
  // Follow the cross-section from the outside bottom to the inside floor.
  const rings = [[16, 0], [18, 2], [18, 28], [16, 30], [14, 30], [16, 28], [16, 2]]
  const positions: number[] = []
  const indices: number[] = []
  for (const [radius, z] of rings) {
    for (let i = 0; i < segments; i++) {
      const angle = i * Math.PI * 2 / segments
      positions.push(radius * Math.cos(angle), radius * Math.sin(angle), z)
    }
  }
  for (let ring = 0; ring < rings.length - 1; ring++) {
    for (let i = 0; i < segments; i++) {
      const next = (i + 1) % segments
      const a = ring * segments + i, b = ring * segments + next
      const c = (ring + 1) * segments + i, d = (ring + 1) * segments + next
      indices.push(a, b, c, b, d, c)
    }
  }
  const bottom = positions.length / 3
  positions.push(0, 0, 0, 0, 0, 2)
  for (let i = 0; i < segments; i++) {
    const next = (i + 1) % segments
    indices.push(bottom, next, i)
    indices.push(bottom + 1, 6 * segments + i, 6 * segments + next)
  }
  return documentFromGeometry('Practice cup.3mf', new Float32Array(positions), new Uint32Array(indices))
}
