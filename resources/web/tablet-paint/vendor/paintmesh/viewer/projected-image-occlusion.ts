import * as THREE from 'three'
import { imageProjectorDepth, type EffectiveImageProjector } from '../core/image/projector.ts'
import type { ProjectorDepthMap } from '../core/image/depth-map.ts'

export interface ImageOcclusionBlocker {
  instanceIndex: number
  geometry: THREE.BufferGeometry
  matrix: THREE.Matrix4
  visible: boolean
}

export interface ImageOcclusionBinding {
  key: string
  depthTexture: THREE.DepthTexture
  matrix: THREE.Matrix4
}

interface ImageOcclusionResource extends ImageOcclusionBinding {
  target: THREE.WebGLRenderTarget
  camera: THREE.OrthographicCamera
  direction: THREE.Vector3
  right: THREE.Vector3
  up: THREE.Vector3
  dirty: boolean
}

/** GPU first-surface depth pass shared by projected-image preview and Image Bake. */
export class ProjectedImageOcclusion {
  private readonly renderer: THREE.WebGLRenderer
  private readonly sceneSize: number
  private readonly scene = new THREE.Scene()
  private readonly blockers = new Map<number, THREE.Mesh>()
  private readonly resources = new Map<string, ImageOcclusionResource>()
  private readonly material = new THREE.MeshDepthMaterial({
    depthPacking: THREE.RGBADepthPacking,
    side: THREE.DoubleSide,
    polygonOffset: true,
    polygonOffsetFactor: 1,
    polygonOffsetUnits: 2,
  })

  constructor(renderer: THREE.WebGLRenderer, sceneSize: number) {
    this.renderer = renderer
    this.sceneSize = sceneSize
    this.scene.overrideMaterial = this.material
  }

  setClippingPlanes(planes: readonly THREE.Plane[]): void {
    this.material.clippingPlanes = [...planes]
    this.material.needsUpdate = true
    this.markDirty()
  }

  setBlockers(blockers: readonly ImageOcclusionBlocker[]): void {
    this.scene.clear()
    this.blockers.clear()
    for (const blocker of blockers) {
      if (!blocker.geometry.boundingBox) blocker.geometry.computeBoundingBox()
      const mesh = new THREE.Mesh(blocker.geometry, this.material)
      mesh.matrixAutoUpdate = false
      mesh.frustumCulled = false
      mesh.matrix.copy(blocker.matrix)
      mesh.visible = blocker.visible
      this.scene.add(mesh)
      this.blockers.set(blocker.instanceIndex, mesh)
    }
    this.scene.updateMatrixWorld(true)
    this.markDirty()
  }

  syncBlockers(updates: readonly Omit<ImageOcclusionBlocker, 'geometry'>[]): void {
    for (const update of updates) {
      const mesh = this.blockers.get(update.instanceIndex)
      if (!mesh) continue
      mesh.matrix.copy(update.matrix)
      mesh.visible = update.visible
    }
    this.scene.updateMatrixWorld(true)
    this.markDirty()
  }

  bind(projector: EffectiveImageProjector): ImageOcclusionBinding | null {
    if (this.blockers.size === 0) return null
    const key = this.projectorKey(projector)
    const existing = this.resources.get(key)
    if (existing) return existing

    const size = 512
    const target = new THREE.WebGLRenderTarget(size, size, {
      minFilter: THREE.NearestFilter,
      magFilter: THREE.NearestFilter,
      depthBuffer: true,
      stencilBuffer: false,
    })
    target.texture.generateMipmaps = false
    target.depthTexture = new THREE.DepthTexture(size, size, THREE.UnsignedIntType)
    target.depthTexture.format = THREE.DepthFormat
    target.depthTexture.minFilter = THREE.NearestFilter
    target.depthTexture.magFilter = THREE.NearestFilter

    const direction = new THREE.Vector3(
      projector.direction.x,
      projector.direction.y,
      projector.direction.z
    ).normalize()
    const up = new THREE.Vector3(projector.up.x, projector.up.y, projector.up.z).normalize()
    const right = new THREE.Vector3().crossVectors(direction, up).normalize()
    if (right.dot(new THREE.Vector3(projector.right.x, projector.right.y, projector.right.z)) < 0) {
      right.negate()
      up.negate()
    }
    const resource: ImageOcclusionResource = {
      key,
      target,
      depthTexture: target.depthTexture,
      camera: new THREE.OrthographicCamera(-1, 1, 1, -1, 0.01, this.sceneSize * 4),
      matrix: new THREE.Matrix4(),
      direction,
      right,
      up,
      dirty: true,
    }
    this.resources.set(key, resource)
    return resource
  }

  prune(activeKeys: ReadonlySet<string>): void {
    for (const [key, resource] of this.resources) {
      if (activeKeys.has(key)) continue
      resource.target.dispose()
      this.resources.delete(key)
    }
  }

  flush(): void {
    const dirty = [...this.resources.values()].filter((resource) => resource.dirty)
    if (dirty.length === 0) return
    const previousTarget = this.renderer.getRenderTarget()
    const previousClearColor = this.renderer.getClearColor(new THREE.Color()).clone()
    const previousClearAlpha = this.renderer.getClearAlpha()
    this.renderer.setClearColor(0xffffff, 1)
    for (const resource of dirty) {
      resource.dirty = false
      this.renderer.setRenderTarget(resource.target)
      this.renderer.clear(true, true, true)
      if (this.configureCamera(resource)) this.renderer.render(this.scene, resource.camera)
    }
    this.renderer.setRenderTarget(previousTarget)
    this.renderer.setClearColor(previousClearColor, previousClearAlpha)
  }

  captureDepthMaps(
    projectorsByLayer: ReadonlyMap<number, EffectiveImageProjector>
  ): Map<number, ProjectorDepthMap> {
    const bindings = new Map<number, ImageOcclusionResource>()
    for (const [layerId, projector] of projectorsByLayer) {
      const binding = this.bind(projector)
      if (binding) bindings.set(layerId, binding as ImageOcclusionResource)
    }
    this.flush()
    const depthMaps = new Map<number, ProjectorDepthMap>()
    for (const [layerId, resource] of bindings) {
      const width = resource.target.width
      const height = resource.target.height
      const pixels = new Uint8Array(width * height * 4)
      try {
        this.renderer.readRenderTargetPixels(resource.target, 0, 0, width, height, pixels)
        depthMaps.set(layerId, { width, height, pixels, matrix: resource.matrix.toArray() })
      } catch {
        // Caller supplies BVH fallback for WebGL implementations rejecting readback.
      }
    }
    return depthMaps
  }

  clear(): void {
    this.scene.clear()
    this.blockers.clear()
    for (const resource of this.resources.values()) resource.target.dispose()
    this.resources.clear()
  }

  dispose(): void {
    this.clear()
    this.material.dispose()
  }

  private projectorKey(projector: EffectiveImageProjector): string {
    const direction = new THREE.Vector3(
      projector.direction.x,
      projector.direction.y,
      projector.direction.z
    ).normalize()
    return [direction.x, direction.y, direction.z].map((value) => value.toFixed(5)).join(':')
  }

  private markDirty(): void {
    for (const resource of this.resources.values()) resource.dirty = true
  }

  private configureCamera(resource: ImageOcclusionResource): boolean {
    this.scene.updateMatrixWorld(true)
    let minRight = Infinity
    let maxRight = -Infinity
    let minUp = Infinity
    let maxUp = -Infinity
    let minDepth = Infinity
    let maxDepth = -Infinity
    const point = new THREE.Vector3()
    const depthProjector = { center: { x: 0, y: 0, z: 0 }, direction: resource.direction }

    for (const mesh of this.blockers.values()) {
      if (!mesh.visible || !mesh.geometry.boundingBox) continue
      const box = mesh.geometry.boundingBox
      for (const x of [box.min.x, box.max.x]) {
        for (const y of [box.min.y, box.max.y]) {
          for (const z of [box.min.z, box.max.z]) {
            point.set(x, y, z).applyMatrix4(mesh.matrixWorld)
            const horizontal = point.dot(resource.right)
            const vertical = point.dot(resource.up)
            const depth = imageProjectorDepth(point, depthProjector)
            minRight = Math.min(minRight, horizontal)
            maxRight = Math.max(maxRight, horizontal)
            minUp = Math.min(minUp, vertical)
            maxUp = Math.max(maxUp, vertical)
            minDepth = Math.min(minDepth, depth)
            maxDepth = Math.max(maxDepth, depth)
          }
        }
      }
    }
    if (!Number.isFinite(minDepth)) return false

    const spanRight = Math.max(maxRight - minRight, 1)
    const spanUp = Math.max(maxUp - minUp, 1)
    const spanDepth = Math.max(maxDepth - minDepth, 1)
    const padding = Math.max(spanRight, spanUp, spanDepth) * 0.025 + 0.5
    const camera = resource.camera
    camera.left = -spanRight / 2 - padding
    camera.right = spanRight / 2 + padding
    camera.bottom = -spanUp / 2 - padding
    camera.top = spanUp / 2 + padding
    camera.near = 0.01
    camera.far = spanDepth + padding * 2
    camera.position
      .copy(resource.right).multiplyScalar((minRight + maxRight) / 2)
      .addScaledVector(resource.up, (minUp + maxUp) / 2)
      .addScaledVector(resource.direction, minDepth - padding)
    camera.up.copy(resource.up)
    camera.lookAt(camera.position.clone().add(resource.direction))
    camera.updateProjectionMatrix()
    camera.updateMatrixWorld(true)
    resource.matrix.multiplyMatrices(camera.projectionMatrix, camera.matrixWorldInverse)
    return true
  }
}
