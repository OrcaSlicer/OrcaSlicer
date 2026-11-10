export interface ColorInsideLinesTarget {
  meshIndex: number
  instanceIndex: number
  seedTriangle: number
  adjacency: Int32Array
  faceNormals: Float32Array
  /** Non-indexed source triangles: nine floats per triangle. */
  positions: Float32Array
  mode: 'angle' | 'depth'
  thresholdDeg: number
  depthMm: number
  /** Local-space projection producing signed world-space millimeters. */
  depthProjection?: readonly [number, number, number]
}

/**
 * Stroke-scoped paint region. First touched triangle chooses one connected
 * surface; later stamps cannot cross an edge sharper than thresholdDeg.
 */
export class ColorInsideLinesStroke {
  private meshIndex = -1
  private instanceIndex = -1
  private allowed = new Uint8Array()

  get active(): boolean {
    return this.allowed.length > 0
  }

  begin(target: ColorInsideLinesTarget): void {
    const triangleCount = Math.floor(target.faceNormals.length / 3)
    if (
      target.seedTriangle < 0 ||
      target.seedTriangle >= triangleCount ||
      target.adjacency.length < triangleCount * 3 ||
      target.positions.length < triangleCount * 9
    ) {
      this.clear()
      return
    }

    this.meshIndex = target.meshIndex
    this.instanceIndex = target.instanceIndex
    this.allowed = new Uint8Array(triangleCount)
    const queue = new Int32Array(triangleCount)
    const thresholdDeg = Number.isFinite(target.thresholdDeg)
      ? Math.min(Math.max(target.thresholdDeg, 0), 180)
      : 0
    const depthMm = Number.isFinite(target.depthMm) ? Math.max(target.depthMm, 0) : 0
    const cosineLimit = Math.cos((thresholdDeg * Math.PI) / 180)
    const seedOffset = target.seedTriangle * 9
    const planeX = target.positions[seedOffset]
    const planeY = target.positions[seedOffset + 1]
    const planeZ = target.positions[seedOffset + 2]
    const depthProjection = target.depthProjection ?? [
      target.faceNormals[target.seedTriangle * 3],
      target.faceNormals[target.seedTriangle * 3 + 1],
      target.faceNormals[target.seedTriangle * 3 + 2],
    ]
    let head = 0
    let tail = 1
    queue[0] = target.seedTriangle
    this.allowed[target.seedTriangle] = 1

    while (head < tail) {
      const triangle = queue[head++]
      for (let edge = 0; edge < 3; edge++) {
        const neighbor = target.adjacency[triangle * 3 + edge]
        if (neighbor < 0 || neighbor >= triangleCount || this.allowed[neighbor]) continue
        if (target.mode === 'angle') {
          const dot =
            target.faceNormals[triangle * 3] * target.faceNormals[neighbor * 3] +
            target.faceNormals[triangle * 3 + 1] * target.faceNormals[neighbor * 3 + 1] +
            target.faceNormals[triangle * 3 + 2] * target.faceNormals[neighbor * 3 + 2]
          if (dot < cosineLimit) continue
        } else {
          const offset = neighbor * 9
          const centroidX =
            (target.positions[offset] + target.positions[offset + 3] + target.positions[offset + 6]) / 3
          const centroidY =
            (target.positions[offset + 1] + target.positions[offset + 4] + target.positions[offset + 7]) / 3
          const centroidZ =
            (target.positions[offset + 2] + target.positions[offset + 5] + target.positions[offset + 8]) / 3
          const distance = Math.abs(
            (centroidX - planeX) * depthProjection[0] +
            (centroidY - planeY) * depthProjection[1] +
            (centroidZ - planeZ) * depthProjection[2]
          )
          if (distance > depthMm) continue
        }
        this.allowed[neighbor] = 1
        queue[tail++] = neighbor
      }
    }
  }

  allows(meshIndex: number, instanceIndex: number, triangleIndex: number): boolean {
    return (
      meshIndex === this.meshIndex &&
      instanceIndex === this.instanceIndex &&
      triangleIndex >= 0 &&
      triangleIndex < this.allowed.length &&
      this.allowed[triangleIndex] === 1
    )
  }

  matches(meshIndex: number, instanceIndex: number): boolean {
    return this.active && meshIndex === this.meshIndex && instanceIndex === this.instanceIndex
  }

  clear(): void {
    this.meshIndex = -1
    this.instanceIndex = -1
    this.allowed = new Uint8Array()
  }
}
