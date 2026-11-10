import * as THREE from 'three'
import type { AdaptivePaintNode, PaintState } from '../core/types.ts'
import { visitAdaptiveLeaves, type AdaptiveTriangle } from '../core/paint/adaptive.ts'

interface AdaptiveRenderChunk {
  tree: AdaptivePaintNode
  positions: Float32Array
  normals: Float32Array
  colors: Float32Array
}

interface AdaptivePaintSource {
  meshIndex: number
  sourceGeometry: THREE.BufferGeometry
  faceNormals: Float32Array
  geometry: THREE.BufferGeometry
  surfaceMeshes: THREE.Mesh[]
  wireMeshes: THREE.Mesh[]
  activeTriangles: Set<number>
  renderCache: Map<number, AdaptiveRenderChunk>
  capacity: number
}

export interface AdaptivePaintRendererOptions {
  wireMaterial: THREE.Material
  paintState(meshIndex: number, triangleIndex: number): PaintState | null
  colorForState(state: PaintState | null): string
  setDetailVisibility(object: THREE.Object3D, visible: boolean): void
}

export interface AdaptivePaintSourceInput {
  meshIndex: number
  sourceGeometry: THREE.BufferGeometry
  faceNormals: Float32Array
}

/**
 * Owns sparse Adaptive Paint preview geometry, cache invalidation, GPU buffer
 * growth, and frame-batched uploads. Source geometry remains unchanged.
 */
export class AdaptivePaintRenderer {
  private options: AdaptivePaintRendererOptions
  private material: THREE.MeshStandardMaterial
  private sources = new Map<number, AdaptivePaintSource>()
  private dirty = new Set<AdaptivePaintSource>()
  private colorCache = new Map<string, [number, number, number]>()
  private wireframe = false

  constructor(options: AdaptivePaintRendererOptions) {
    this.options = options
    this.material = new THREE.MeshStandardMaterial({
      vertexColors: true,
      roughness: 0.75,
      metalness: 0.05,
      polygonOffset: true,
      polygonOffsetFactor: -2,
      polygonOffsetUnits: -2,
    })
  }

  registerSource(input: AdaptivePaintSourceInput): void {
    if (this.sources.has(input.meshIndex)) {
      throw new Error(`Adaptive Paint source ${input.meshIndex} is already registered`)
    }
    const position = input.sourceGeometry.getAttribute('position')
    if (!position || position.itemSize !== 3 || position.count % 3 !== 0) {
      throw new Error(`Adaptive Paint source ${input.meshIndex} must contain non-indexed triangles`)
    }
    const triangleCount = position.count / 3
    if (input.faceNormals.length < triangleCount * 3) {
      throw new Error(`Adaptive Paint source ${input.meshIndex} has incomplete face normals`)
    }

    const activeTriangles = new Set<number>()
    for (let triangleIndex = 0; triangleIndex < triangleCount; triangleIndex++) {
      if (this.options.paintState(input.meshIndex, triangleIndex)?.kind === 'adaptive') {
        activeTriangles.add(triangleIndex)
      }
    }
    const source: AdaptivePaintSource = {
      ...input,
      geometry: new THREE.BufferGeometry(),
      surfaceMeshes: [],
      wireMeshes: [],
      activeTriangles,
      renderCache: new Map(),
      capacity: 0,
    }
    source.geometry.setDrawRange(0, 0)
    this.sources.set(input.meshIndex, source)
    this.dirty.add(source)
  }

  attachInstance(meshIndex: number, parent: THREE.Object3D): void {
    const source = this.requireSource(meshIndex)
    const surface = new THREE.Mesh(source.geometry, this.material)
    surface.name = 'Adaptive Paint'
    surface.userData.assemblyDetail = true
    surface.userData.assemblyDesiredVisible = false
    surface.raycast = () => {}
    surface.renderOrder = 0.5
    parent.add(surface)
    source.surfaceMeshes.push(surface)

    const wire = new THREE.Mesh(source.geometry, this.options.wireMaterial)
    wire.name = 'Adaptive Paint Wireframe'
    wire.userData.assemblyDetail = true
    const hasPaint = source.geometry.drawRange.count > 0
    wire.userData.assemblyDesiredVisible = this.wireframe && hasPaint
    wire.raycast = () => {}
    wire.renderOrder = 1.1
    parent.add(wire)
    source.wireMeshes.push(wire)

    this.options.setDetailVisibility(surface, hasPaint)
    this.options.setDetailVisibility(wire, this.wireframe && hasPaint)
  }

  syncTriangles(meshIndex: number, triangleIndices: readonly number[]): void {
    const source = this.sources.get(meshIndex)
    if (!source || triangleIndices.length === 0) return
    const triangleCount = source.sourceGeometry.getAttribute('position').count / 3
    let changed = false
    for (const triangleIndex of triangleIndices) {
      if (!Number.isInteger(triangleIndex) || triangleIndex < 0 || triangleIndex >= triangleCount) continue
      const wasAdaptive = source.activeTriangles.has(triangleIndex)
      const isAdaptive = this.options.paintState(meshIndex, triangleIndex)?.kind === 'adaptive'
      if (isAdaptive) source.activeTriangles.add(triangleIndex)
      else source.activeTriangles.delete(triangleIndex)
      if (wasAdaptive || isAdaptive) {
        changed = true
      }
    }
    if (changed) this.dirty.add(source)
  }

  refreshColors(): void {
    this.colorCache.clear()
    for (const source of this.sources.values()) {
      source.renderCache.clear()
      this.dirty.add(source)
    }
    this.flush()
  }

  flush(): void {
    if (this.dirty.size === 0) return
    const dirty = [...this.dirty]
    this.dirty.clear()
    for (const source of dirty) this.refreshSource(source)
  }

  setWireframe(visible: boolean): void {
    this.wireframe = visible
    for (const source of this.sources.values()) {
      const hasPaint = source.geometry.drawRange.count > 0
      for (const wire of source.wireMeshes) {
        this.options.setDetailVisibility(wire, visible && hasPaint)
      }
    }
  }

  setClippingPlanes(planes: readonly THREE.Plane[]): void {
    this.material.clippingPlanes = [...planes]
    this.material.needsUpdate = true
  }

  clear(): void {
    this.dirty.clear()
    for (const source of this.sources.values()) {
      for (const mesh of [...source.surfaceMeshes, ...source.wireMeshes]) mesh.removeFromParent()
      source.geometry.dispose()
      source.renderCache.clear()
    }
    this.sources.clear()
    this.colorCache.clear()
  }

  dispose(): void {
    this.clear()
    this.material.dispose()
  }

  private requireSource(meshIndex: number): AdaptivePaintSource {
    const source = this.sources.get(meshIndex)
    if (!source) throw new Error(`Adaptive Paint source ${meshIndex} is not registered`)
    return source
  }

  private sourceTriangle(source: AdaptivePaintSource, triangleIndex: number): AdaptiveTriangle {
    const positions = source.sourceGeometry.getAttribute('position').array as Float32Array
    const offset = triangleIndex * 9
    return [
      { x: positions[offset], y: positions[offset + 1], z: positions[offset + 2] },
      { x: positions[offset + 3], y: positions[offset + 4], z: positions[offset + 5] },
      { x: positions[offset + 6], y: positions[offset + 7], z: positions[offset + 8] },
    ]
  }

  private rgbFor(hex: string): [number, number, number] {
    let rgb = this.colorCache.get(hex)
    if (!rgb) {
      const color = new THREE.Color()
      color.setStyle(hex)
      rgb = [color.r, color.g, color.b]
      this.colorCache.set(hex, rgb)
    }
    return rgb
  }

  private buildChunk(
    source: AdaptivePaintSource,
    triangleIndex: number,
    tree: AdaptivePaintNode
  ): AdaptiveRenderChunk {
    const positions: number[] = []
    const normals: number[] = []
    const colors: number[] = []
    const nx = source.faceNormals[triangleIndex * 3]
    const ny = source.faceNormals[triangleIndex * 3 + 1]
    const nz = source.faceNormals[triangleIndex * 3 + 2]
    visitAdaptiveLeaves(tree, this.sourceTriangle(source, triangleIndex), (leaf, triangle) => {
      const leafState: PaintState | null = leaf.slot === 0 ? null : { kind: 'whole', slot: leaf.slot }
      const [r, g, b] = this.rgbFor(this.options.colorForState(leafState))
      for (const point of triangle) {
        positions.push(point.x, point.y, point.z)
        normals.push(nx, ny, nz)
        colors.push(r, g, b)
      }
    })
    return {
      tree,
      positions: new Float32Array(positions),
      normals: new Float32Array(normals),
      colors: new Float32Array(colors),
    }
  }

  private ensureCapacity(source: AdaptivePaintSource, required: number): void {
    if (source.capacity >= required) return
    let capacity = Math.max(source.capacity, 9)
    while (capacity < required) capacity *= 2

    source.geometry.dispose()
    for (const name of ['position', 'normal', 'color'] as const) {
      const attribute = new THREE.BufferAttribute(new Float32Array(capacity), 3)
      attribute.setUsage(THREE.DynamicDrawUsage)
      source.geometry.setAttribute(name, attribute)
    }
    source.geometry.boundingSphere = source.sourceGeometry.boundingSphere?.clone() ?? null
    source.capacity = capacity
  }

  private refreshSource(source: AdaptivePaintSource): void {
    const chunks: AdaptiveRenderChunk[] = []
    const active = new Set<number>()
    for (const triangleIndex of source.activeTriangles) {
      const state = this.options.paintState(source.meshIndex, triangleIndex)
      if (state?.kind !== 'adaptive') continue
      active.add(triangleIndex)
      let chunk = source.renderCache.get(triangleIndex)
      if (!chunk || chunk.tree !== state.tree) {
        chunk = this.buildChunk(source, triangleIndex, state.tree)
        source.renderCache.set(triangleIndex, chunk)
      }
      chunks.push(chunk)
    }
    source.activeTriangles = active
    for (const triangleIndex of source.renderCache.keys()) {
      if (!active.has(triangleIndex)) source.renderCache.delete(triangleIndex)
    }

    const required = chunks.reduce((total, chunk) => total + chunk.positions.length, 0)
    this.ensureCapacity(source, required)
    if (required > 0) {
      const position = source.geometry.getAttribute('position') as THREE.BufferAttribute
      const normal = source.geometry.getAttribute('normal') as THREE.BufferAttribute
      const color = source.geometry.getAttribute('color') as THREE.BufferAttribute
      const positionArray = position.array as Float32Array
      const normalArray = normal.array as Float32Array
      const colorArray = color.array as Float32Array
      let offset = 0
      for (const chunk of chunks) {
        positionArray.set(chunk.positions, offset)
        normalArray.set(chunk.normals, offset)
        colorArray.set(chunk.colors, offset)
        offset += chunk.positions.length
      }
      for (const attribute of [position, normal, color]) {
        attribute.clearUpdateRanges()
        attribute.addUpdateRange(0, required)
        attribute.needsUpdate = true
      }
    }
    source.geometry.setDrawRange(0, required / 3)
    const hasPaint = required > 0
    for (const mesh of source.surfaceMeshes) this.options.setDetailVisibility(mesh, hasPaint)
    for (const mesh of source.wireMeshes) {
      this.options.setDetailVisibility(mesh, this.wireframe && hasPaint)
    }
  }
}
