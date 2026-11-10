export interface PhysicsVec3 { x: number; y: number; z: number }
export interface PhysicsBox { min: PhysicsVec3; max: PhysicsVec3 }

/** Smallest translation separating one AABB from bed and static obstacles. */
export function collisionCorrection(
  moving: PhysicsBox,
  obstacles: readonly PhysicsBox[],
  bedZ = 0,
  clearance = 0.02
): PhysicsVec3 {
  const correction = { x: 0, y: 0, z: Math.max(0, bedZ - moving.min.z) }
  const shifted = (): PhysicsBox => ({
    min: { x: moving.min.x + correction.x, y: moving.min.y + correction.y, z: moving.min.z + correction.z },
    max: { x: moving.max.x + correction.x, y: moving.max.y + correction.y, z: moving.max.z + correction.z },
  })
  for (const obstacle of obstacles) {
    const box = shifted()
    const overlapX = Math.min(box.max.x, obstacle.max.x) - Math.max(box.min.x, obstacle.min.x)
    const overlapY = Math.min(box.max.y, obstacle.max.y) - Math.max(box.min.y, obstacle.min.y)
    const overlapZ = Math.min(box.max.z, obstacle.max.z) - Math.max(box.min.z, obstacle.min.z)
    if (overlapX <= 0 || overlapY <= 0 || overlapZ <= 0) continue
    const movingCenter = {
      x: (box.min.x + box.max.x) / 2,
      y: (box.min.y + box.max.y) / 2,
      z: (box.min.z + box.max.z) / 2,
    }
    const obstacleCenter = {
      x: (obstacle.min.x + obstacle.max.x) / 2,
      y: (obstacle.min.y + obstacle.max.y) / 2,
      z: (obstacle.min.z + obstacle.max.z) / 2,
    }
    const overlaps = [overlapX, overlapY, overlapZ]
    const axis = overlaps.indexOf(Math.min(...overlaps)) as 0 | 1 | 2
    const key = (['x', 'y', 'z'] as const)[axis]
    const direction = movingCenter[key] >= obstacleCenter[key] ? 1 : -1
    correction[key] += direction * (overlaps[axis] + clearance)
  }
  return correction
}

/** Compatibility alias for extracted Paintmesh callers. */
export const assemblyCollisionCorrection = collisionCorrection

export function hasPhysicsCorrection(value: PhysicsVec3): boolean {
  return Math.abs(value.x) + Math.abs(value.y) + Math.abs(value.z) > 1e-6
}

export function dominantCollisionNormal(correction: PhysicsVec3): PhysicsVec3 {
  const axes = [Math.abs(correction.x), Math.abs(correction.y), Math.abs(correction.z)]
  const axis = axes.indexOf(Math.max(...axes))
  if (axis === 0) return { x: Math.sign(correction.x), y: 0, z: 0 }
  if (axis === 1) return { x: 0, y: Math.sign(correction.y), z: 0 }
  return { x: 0, y: 0, z: Math.sign(correction.z) }
}

export function resolveLinearImpact(
  velocity: PhysicsVec3,
  normal: PhysicsVec3,
  restitution = 0.1,
  friction = 0.28
): PhysicsVec3 {
  const normalSpeed = velocity.x * normal.x + velocity.y * normal.y + velocity.z * normal.z
  const tangent = {
    x: velocity.x - normal.x * normalSpeed,
    y: velocity.y - normal.y * normalSpeed,
    z: velocity.z - normal.z * normalSpeed,
  }
  const outgoingNormalSpeed = normalSpeed < 0 ? -normalSpeed * restitution : normalSpeed
  const tangentScale = Math.max(0, 1 - friction)
  return {
    x: tangent.x * tangentScale + normal.x * outgoingNormalSpeed,
    y: tangent.y * tangentScale + normal.y * outgoingNormalSpeed,
    z: tangent.z * tangentScale + normal.z * outgoingNormalSpeed,
  }
}
