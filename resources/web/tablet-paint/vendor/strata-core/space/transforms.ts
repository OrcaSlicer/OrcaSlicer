import { Box3, Euler, Matrix4, Quaternion, Vector3, type Object3D } from 'three'
import { geometryBounds, type GeometryBounds, type IndexedGeometry } from './geometry.js'

export interface MeshTransform {
  positionMm: { x: number; y: number; z: number }
  rotationDeg: { x: number; y: number; z: number }
  scale: { x: number; y: number; z: number }
}

export interface PlanarScale {
  x: number
  y: number
}

export function identityMeshTransform(): MeshTransform {
  return {
    positionMm: { x: 0, y: 0, z: 0 },
    rotationDeg: { x: 0, y: 0, z: 0 },
    scale: { x: 1, y: 1, z: 1 },
  }
}

export function cloneMeshTransform(transform: MeshTransform): MeshTransform {
  return {
    positionMm: { ...transform.positionMm },
    rotationDeg: { ...transform.rotationDeg },
    scale: { ...transform.scale },
  }
}

function finiteValues(transform: MeshTransform): number[] {
  return [
    transform.positionMm.x, transform.positionMm.y, transform.positionMm.z,
    transform.rotationDeg.x, transform.rotationDeg.y, transform.rotationDeg.z,
    transform.scale.x, transform.scale.y, transform.scale.z,
  ]
}

export function meshTransformMatrix(geometry: IndexedGeometry, transform: MeshTransform): Matrix4 {
  if (!finiteValues(transform).every(Number.isFinite)) throw new Error('Model transform contains invalid values')
  if ([transform.scale.x, transform.scale.y, transform.scale.z].some((value) => Math.abs(value) < 1e-6)) {
    throw new Error('Model scale must be larger than zero')
  }
  const pivot = new Vector3(...geometryBounds(geometry).center)
  const position = pivot.clone().add(new Vector3(
    transform.positionMm.x,
    transform.positionMm.y,
    transform.positionMm.z
  ))
  const rotation = new Quaternion().setFromEuler(new Euler(
    transform.rotationDeg.x * Math.PI / 180,
    transform.rotationDeg.y * Math.PI / 180,
    transform.rotationDeg.z * Math.PI / 180,
    'XYZ'
  ))
  const scale = new Vector3(transform.scale.x, transform.scale.y, transform.scale.z)
  return new Matrix4()
    .compose(position, rotation, scale)
    .multiply(new Matrix4().makeTranslation(-pivot.x, -pivot.y, -pivot.z))
}

function transformedPoint(matrix: Matrix4, x: number, y: number, z: number): [number, number, number] {
  const point = new Vector3(x, y, z).applyMatrix4(matrix)
  return [point.x, point.y, point.z]
}

/** Bake printable model-preparation transform into vertex coordinates. */
export function transformGeometry(geometry: IndexedGeometry, transform: MeshTransform): IndexedGeometry {
  const matrix = meshTransformMatrix(geometry, transform)
  const positions = new Float32Array(geometry.positions.length)
  for (let index = 0; index < geometry.positions.length; index += 3) {
    positions.set(transformedPoint(
      matrix,
      geometry.positions[index],
      geometry.positions[index + 1],
      geometry.positions[index + 2]
    ), index)
  }
  const reflected = transform.scale.x * transform.scale.y * transform.scale.z < 0
  const indices = new Uint32Array(geometry.indices)
  if (reflected) {
    for (let index = 0; index < indices.length; index += 3) {
      const swap = indices[index + 1]
      indices[index + 1] = indices[index + 2]
      indices[index + 2] = swap
    }
  }
  return { positions, indices }
}

/** Cheap transformed AABB; only eight source corners need conversion. */
export function transformedGeometryBounds(
  geometry: IndexedGeometry,
  transform: MeshTransform
): GeometryBounds {
  const source = geometryBounds(geometry)
  const matrix = meshTransformMatrix(geometry, transform)
  const min: [number, number, number] = [Infinity, Infinity, Infinity]
  const max: [number, number, number] = [-Infinity, -Infinity, -Infinity]
  for (const x of [source.min[0], source.max[0]]) {
    for (const y of [source.min[1], source.max[1]]) {
      for (const z of [source.min[2], source.max[2]]) {
        const point = transformedPoint(matrix, x, y, z)
        for (let axis = 0; axis < 3; axis++) {
          min[axis] = Math.min(min[axis], point[axis])
          max[axis] = Math.max(max[axis], point[axis])
        }
      }
    }
  }
  const size: [number, number, number] = [max[0] - min[0], max[1] - min[1], max[2] - min[2]]
  return {
    min,
    max,
    size,
    center: [(min[0] + max[0]) / 2, (min[1] + max[1]) / 2, (min[2] + max[2]) / 2],
  }
}

export function placeMeshTransformOnBed(
  geometry: IndexedGeometry,
  transform: MeshTransform,
  bedZ = 0
): MeshTransform {
  if (!Number.isFinite(bedZ)) throw new Error('Build plate height is invalid')
  const placed = cloneMeshTransform(transform)
  placed.positionMm.z += bedZ - transformedGeometryBounds(geometry, placed).min[2]
  return placed
}

/** Shift complete Three.js object until its lowest point touches plate. */
export function dropObjectToBuildPlate(object: Object3D, plateZ = 0): boolean {
  if (!Number.isFinite(plateZ)) return false
  object.parent?.updateMatrixWorld(true)
  object.updateMatrixWorld(true)
  const bounds = new Box3().setFromObject(object)
  if (bounds.isEmpty() || !Number.isFinite(bounds.min.z)) return false
  const worldPosition = object.getWorldPosition(new Vector3())
  worldPosition.z += plateZ - bounds.min.z
  object.position.copy(object.parent?.worldToLocal(worldPosition) ?? worldPosition)
  object.updateMatrix()
  object.updateMatrixWorld(true)
  return true
}

/** Rotate selected world-space face downward, then rest object on plate. */
export function layObjectFaceOnBuildPlate(
  object: Object3D,
  faceNormalWorld: Vector3,
  plateZ = 0
): boolean {
  if (!Number.isFinite(plateZ) || faceNormalWorld.lengthSq() < 1e-12) return false
  object.parent?.updateMatrixWorld(true)
  object.updateMatrixWorld(true)
  const normal = faceNormalWorld.clone().normalize()
  const deltaWorld = new Quaternion().setFromUnitVectors(normal, new Vector3(0, 0, -1))
  const worldQuaternion = object.getWorldQuaternion(new Quaternion()).premultiply(deltaWorld)
  if (object.parent) {
    const parentWorldQuaternion = object.parent.getWorldQuaternion(new Quaternion())
    object.quaternion.copy(parentWorldQuaternion.invert().multiply(worldQuaternion))
  } else {
    object.quaternion.copy(worldQuaternion)
  }
  object.updateMatrix()
  object.updateMatrixWorld(true)
  return dropObjectToBuildPlate(object, plateZ)
}

export function proportionalPlanarScale(
  start: PlanarScale,
  current: PlanarScale,
  axis: string | null
): PlanarScale {
  if (axis === 'X' && Math.abs(start.x) > 1e-9) {
    return { x: current.x, y: start.y * (current.x / start.x) }
  }
  if (axis === 'Y' && Math.abs(start.y) > 1e-9) {
    return { x: start.x * (current.y / start.y), y: current.y }
  }
  return current
}

export function baseWidthForFinishedWidth(
  baseWidth: number,
  currentFinishedWidth: number,
  nextFinishedWidth: number
): number {
  if (!Number.isFinite(currentFinishedWidth) || currentFinishedWidth <= 1e-9) return nextFinishedWidth
  return baseWidth * (nextFinishedWidth / currentFinishedWidth)
}
