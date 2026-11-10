import * as THREE from 'three'

export type TransformAxis = 'x' | 'y' | 'z'
export type PrecisionTransformEdit =
  | { kind: 'position'; axis: TransformAxis; value: number }
  | { kind: 'size'; axis: TransformAxis; value: number; linked: boolean; space?: 'world' | 'local' }
  | { kind: 'rotation'; axis: TransformAxis; value: number }

/** Optional matrices let adapters measure and edit in Print Space while displaying a different pose. */
export interface PrecisionTarget {
  id: string
  object: THREE.Object3D
  worldMatrix?: THREE.Matrix4
  parentWorldMatrix?: THREE.Matrix4
}

export interface ObjectPose {
  position: THREE.Vector3
  quaternion: THREE.Quaternion
  scale: THREE.Vector3
}

export interface SelectionMeasurements {
  /** Center X/Y and lowest Z, in millimeters. */
  position: THREE.Vector3
  /** Single-object oriented dimensions; multi-selection axis-aligned extent. */
  size: THREE.Vector3
  /** Axis-aligned Print Space extent, independent of the selected object's local rotation. */
  worldSize: THREE.Vector3
  /** Absolute XYZ Euler degrees for one object; null means relative multi-selection rotation. */
  rotation: THREE.Vector3 | null
}

export interface PrecisionTransformResult { id: string; object: THREE.Object3D; pose: ObjectPose }

function world(target: PrecisionTarget) {
  target.object.updateWorldMatrix(true, true)
  return target.worldMatrix?.clone() ?? target.object.matrixWorld.clone()
}

function parentWorld(target: PrecisionTarget) {
  target.object.parent?.updateWorldMatrix(true, false)
  return target.parentWorldMatrix?.clone() ?? target.object.parent?.matrixWorld.clone() ?? new THREE.Matrix4()
}

export function precisionTargets(targets: readonly PrecisionTarget[]) {
  const selected = new Set(targets.map(({ object }) => object))
  const seen = new Set<THREE.Object3D>()
  return targets.filter(({ object }) => {
    if (seen.has(object)) return false
    seen.add(object)
    for (let parent = object.parent; parent; parent = parent.parent) if (selected.has(parent)) return false
    return true
  })
}

function boundsInFrame(targets: readonly PrecisionTarget[], frameInverse = new THREE.Matrix4(), delta = new THREE.Matrix4()) {
  const bounds = new THREE.Box3()
  const point = new THREE.Vector3()
  targets.forEach((target) => {
    const transform = frameInverse.clone().multiply(delta).multiply(world(target))
      .multiply(target.object.matrixWorld.clone().invert())
    target.object.traverse((child) => {
      // Consumers may resolve their own Three module instance through a linked package.
      const mesh = child as THREE.Mesh
      if (!mesh.isMesh) return
      const positions = mesh.geometry.getAttribute('position')
      if (!positions) return
      const matrix = transform.clone().multiply(child.matrixWorld)
      // Vertex bounds remain exact for rotated, irregular artwork (box-corner bounds do not).
      for (let index = 0; index < positions.count; index += 1) {
        bounds.expandByPoint(point.fromBufferAttribute(positions, index).applyMatrix4(matrix))
      }
    })
  })
  return bounds
}

function orientation(targets: readonly PrecisionTarget[]) {
  const quaternion = new THREE.Quaternion()
  if (targets.length === 1) world(targets[0]).decompose(new THREE.Vector3(), quaternion, new THREE.Vector3())
  return quaternion
}

export function measurePrecisionSelection(input: readonly PrecisionTarget[]): SelectionMeasurements | null {
  const targets = precisionTargets(input)
  if (!targets.length) return null
  const bounds = boundsInFrame(targets)
  if (bounds.isEmpty()) return null
  const quaternion = orientation(targets)
  const oriented = boundsInFrame(targets, new THREE.Matrix4().makeRotationFromQuaternion(quaternion).invert())
  const position = bounds.getCenter(new THREE.Vector3())
  position.z = bounds.min.z
  const euler = new THREE.Euler().setFromQuaternion(quaternion, 'XYZ')
  return {
    position, size: oriented.getSize(new THREE.Vector3()), worldSize: bounds.getSize(new THREE.Vector3()),
    rotation: targets.length === 1
      ? new THREE.Vector3(euler.x, euler.y, euler.z).multiplyScalar(180 / Math.PI) : null,
  }
}

export function poseFromMatrix(matrix: THREE.Matrix4): ObjectPose {
  const pose = { position: new THREE.Vector3(), quaternion: new THREE.Quaternion(), scale: new THREE.Vector3() }
  matrix.decompose(pose.position, pose.quaternion, pose.scale)
  const reconstructed = new THREE.Matrix4().compose(pose.position, pose.quaternion, pose.scale)
  if (matrix.elements.some((value, index) => !Number.isFinite(value)
    || Math.abs(value - reconstructed.elements[index]) > 1e-6 * Math.max(1, Math.abs(value)))) {
    throw new Error('This would skew a part. Link dimensions or ungroup the part first.')
  }
  if (pose.scale.toArray().some((value) => Math.abs(value) < 0.00001 || Math.abs(value) > 1_000)) {
    throw new Error('That size is outside the supported scale range.')
  }
  return pose
}

/** Plan the complete edit before touching objects, so an invalid member cannot leave a partial edit. */
export function planSelectionDelta(input: readonly PrecisionTarget[], delta: THREE.Matrix4): PrecisionTransformResult[] {
  return precisionTargets(input).map((target) => ({
    id: target.id, object: target.object,
    pose: poseFromMatrix(parentWorld(target).invert().multiply(delta).multiply(world(target))),
  }))
}

export function planPrecisionTransform(input: readonly PrecisionTarget[], edit: PrecisionTransformEdit): PrecisionTransformResult[] {
  if (!Number.isFinite(edit.value) || Math.abs(edit.value) > 100_000) throw new Error('Enter a finite value within ±100,000.')
  const targets = precisionTargets(input)
  const measurements = measurePrecisionSelection(targets)
  if (!measurements) throw new Error('Select a printable part first.')
  const bounds = boundsInFrame(targets)
  const center = bounds.getCenter(new THREE.Vector3())
  let delta: THREE.Matrix4
  if (edit.kind === 'position') {
    const translation = new THREE.Vector3()
    translation[edit.axis] = edit.value - measurements.position[edit.axis]
    delta = new THREE.Matrix4().makeTranslation(translation)
  } else {
    let change: THREE.Matrix4
    if (edit.kind === 'size') {
      if (edit.value < 0.01 || edit.value > 10_000) throw new Error('Size must be between 0.01 and 10,000 mm.')
      const current = (edit.space === 'world' ? measurements.worldSize : measurements.size)[edit.axis]
      if (current < 1e-8) throw new Error('A zero-thickness part cannot be resized on this axis.')
      const ratio = edit.value / current
      const scale = edit.linked ? new THREE.Vector3(ratio, ratio, ratio) : new THREE.Vector3(1, 1, 1)
      scale[edit.axis] = ratio
      const frame = edit.space === 'world' ? new THREE.Matrix4() : new THREE.Matrix4().makeRotationFromQuaternion(orientation(targets))
      change = frame.clone().multiply(new THREE.Matrix4().makeScale(scale.x, scale.y, scale.z)).multiply(frame.invert())
    } else {
      const angles = measurements.rotation?.clone() ?? new THREE.Vector3()
      angles[edit.axis] = edit.value
      const next = new THREE.Quaternion().setFromEuler(new THREE.Euler(
        THREE.MathUtils.degToRad(angles.x), THREE.MathUtils.degToRad(angles.y), THREE.MathUtils.degToRad(angles.z), 'XYZ',
      ))
      change = new THREE.Matrix4().makeRotationFromQuaternion(next.multiply(orientation(targets).invert()))
    }
    delta = new THREE.Matrix4().makeTranslation(center).multiply(change)
      .multiply(new THREE.Matrix4().makeTranslation(center.clone().negate()))
    // Resizing and rotating keep the selection seated at the same height.
    const nextBounds = boundsInFrame(targets, new THREE.Matrix4(), delta)
    delta.premultiply(new THREE.Matrix4().makeTranslation(0, 0, bounds.min.z - nextBounds.min.z))
  }
  return planSelectionDelta(targets, delta)
}
