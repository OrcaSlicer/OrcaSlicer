import * as THREE from 'three'
import type { MeshBVH } from 'three-mesh-bvh'
import type { AdaptivePoint } from '../core/paint/adaptive.ts'
import type { Vec3Like } from '../core/image/projector.ts'

export interface ProjectionBlocker {
  instanceIndex: number
  matrix: THREE.Matrix4
  bvh: MeshBVH
}

/** First-surface tests shared by image pinning and export visibility fallback. */
export class ProjectedImageVisibility {
  private readonly surfaces: Array<ProjectionBlocker & { inverse: THREE.Matrix4 }>
  private readonly rayDistance: number
  private readonly direction = new THREE.Vector3()
  private readonly worldPoint = new THREE.Vector3()
  private readonly origin = new THREE.Vector3()
  private readonly worldRay = new THREE.Ray()
  private readonly localRay = new THREE.Ray()
  private readonly hitPoint = new THREE.Vector3()
  private readonly firstPoint = new THREE.Vector3()
  private firstInstance = -1
  private firstDepth = Infinity

  constructor(blockers: readonly ProjectionBlocker[], rayDistance: number) {
    this.surfaces = blockers.map((blocker) => ({
      ...blocker,
      matrix: blocker.matrix.clone(),
      inverse: blocker.matrix.clone().invert(),
    }))
    this.rayDistance = rayDistance
  }

  projectToFirstSurface(corners: readonly Vec3Like[], projectorDirection: Vec3Like): Vec3Like[] {
    const direction = this.direction.set(
      projectorDirection.x,
      projectorDirection.y,
      projectorDirection.z
    ).normalize()
    if (direction.lengthSq() === 0) return corners.map((corner) => ({ ...corner }))
    return corners.map((corner) => {
      const target = new THREE.Vector3(corner.x, corner.y, corner.z)
      const origin = target.clone().addScaledVector(direction, -this.rayDistance / 2)
      const hit = this.findFirstHit(origin, direction)
      return hit
        ? { x: this.firstPoint.x, y: this.firstPoint.y, z: this.firstPoint.z }
        : { x: corner.x, y: corner.y, z: corner.z }
    })
  }

  sampleVisible(
    targetInstanceIndex: number,
    point: AdaptivePoint,
    projectorDirection: AdaptivePoint
  ): boolean {
    const direction = this.direction.set(
      projectorDirection.x,
      projectorDirection.y,
      projectorDirection.z
    ).normalize()
    if (direction.lengthSq() === 0) return false
    const origin = this.origin
      .copy(this.worldPoint.set(point.x, point.y, point.z))
      .addScaledVector(direction, -this.rayDistance)
    const hit = this.findFirstHit(origin, direction)
    if (!hit) return false
    const pointDepth = this.rayDistance
    const tolerance = Math.max(0.06, pointDepth * 2e-5)
    return this.firstInstance === targetInstanceIndex && Math.abs(this.firstDepth - pointDepth) <= tolerance
  }

  private findFirstHit(origin: THREE.Vector3, direction: THREE.Vector3): boolean {
    this.worldRay.set(origin, direction)
    this.firstDepth = Infinity
    this.firstInstance = -1
    let found = false
    for (const surface of this.surfaces) {
      this.localRay.copy(this.worldRay).applyMatrix4(surface.inverse)
      const hit = surface.bvh.raycastFirst(this.localRay, THREE.DoubleSide)
      if (!hit) continue
      this.hitPoint.copy(hit.point).applyMatrix4(surface.matrix)
      const depth = this.worldPoint.copy(this.hitPoint).sub(origin).dot(direction)
      if (depth < -0.05 || depth >= this.firstDepth) continue
      this.firstDepth = depth
      this.firstInstance = surface.instanceIndex
      this.firstPoint.copy(this.hitPoint)
      found = true
    }
    return found
  }
}
