import * as THREE from 'three'

export interface BrushViewport {
  width: number
  height: number
}

export interface BrushPoint {
  x: number
  y: number
}

/**
 * Stamp-scoped first-surface cache. Dense source meshes often ask about the
 * same few screen pixels thousands of times; one scene raycast per cell keeps
 * occlusion cost tied to brush area instead of source triangle count.
 */
export class BrushVisibilityCache {
  private depths = new Map<string, number | null>()
  private sampleX = new Map<string, number>()
  private sampleY = new Map<string, number>()
  private readonly cellSize: number
  private raycaster: THREE.Raycaster
  private camera: THREE.Camera
  private targets: THREE.Mesh[]
  private viewport: BrushViewport
  private acceptHit?: (hit: THREE.Intersection) => boolean

  constructor(
    raycaster: THREE.Raycaster,
    camera: THREE.Camera,
    targets: THREE.Mesh[],
    viewport: BrushViewport,
    cellSize: number,
    acceptHit?: (hit: THREE.Intersection) => boolean
  ) {
    this.raycaster = raycaster
    this.camera = camera
    this.targets = targets
    this.viewport = viewport
    this.cellSize = Math.max(cellSize, 1)
    this.acceptHit = acceptHit
  }

  get sampleCount(): number {
    return this.depths.size
  }

  isVisible(screen: BrushPoint, world: THREE.Vector3): boolean {
    const cellX = Math.floor(screen.x / this.cellSize)
    const cellY = Math.floor(screen.y / this.cellSize)
    const key = `${cellX}:${cellY}`
    let firstDepth = this.depths.get(key)
    if (!this.depths.has(key)) {
      // First requested point represents its tiny cell. This avoids eagerly
      // raycasting every pixel in a large brush when only its boundary splits.
      this.sampleX.set(key, screen.x)
      this.sampleY.set(key, screen.y)
      const ndc = new THREE.Vector2(
        (screen.x / Math.max(this.viewport.width, 1)) * 2 - 1,
        -(screen.y / Math.max(this.viewport.height, 1)) * 2 + 1
      )
      this.raycaster.setFromCamera(ndc, this.camera)
      this.raycaster.firstHitOnly = !this.acceptHit
      const intersections = this.raycaster.intersectObjects(this.targets, false)
      const first = this.acceptHit ? intersections.find(this.acceptHit) : intersections[0]
      firstDepth = first?.distance ?? null
      this.depths.set(key, firstDepth)
    }
    if (firstDepth === null || firstDepth === undefined) return false

    const distance = world.distanceTo(this.camera.position)
    const dx = screen.x - (this.sampleX.get(key) ?? screen.x)
    const dy = screen.y - (this.sampleY.get(key) ?? screen.y)
    const pixelDistance = Math.hypot(dx, dy)
    let worldPerPixel = 0
    if (this.camera instanceof THREE.PerspectiveCamera) {
      worldPerPixel =
        (2 * distance * Math.tan((this.camera.fov * Math.PI) / 360)) /
        Math.max(this.viewport.height, 1)
    } else if (this.camera instanceof THREE.OrthographicCamera) {
      worldPerPixel =
        (this.camera.top - this.camera.bottom) /
        Math.max(this.camera.zoom * this.viewport.height, 1)
    }
    const tolerance = Math.max(distance * 1e-4, 0.02, worldPerPixel * (pixelDistance + 0.75))
    return Math.abs(firstDepth - distance) <= tolerance
  }
}

/** Whether another visible mesh can physically block this brush stamp. */
export function brushTouchesCompetingSurface(
  raycaster: THREE.Raycaster,
  camera: THREE.Camera,
  targets: THREE.Mesh[],
  target: THREE.Mesh,
  viewport: BrushViewport,
  center: BrushPoint,
  radius: number,
  acceptHit?: (hit: THREE.Intersection) => boolean
): boolean {
  if (!targets.some((candidate) => candidate !== target)) return false
  const outerSteps = Math.min(40, Math.max(12, Math.ceil((Math.PI * 2 * radius) / 12)))
  const samples: BrushPoint[] = [center]
  const addRing = (scale: number, steps: number, phase: number) => {
    for (let index = 0; index < steps; index++) {
      const angle = phase + (index / steps) * Math.PI * 2
      samples.push({
        x: center.x + Math.cos(angle) * radius * scale,
        y: center.y + Math.sin(angle) * radius * scale,
      })
    }
  }
  addRing(0.55, Math.ceil(outerSteps / 2), Math.PI / outerSteps)
  addRing(0.95, outerSteps, 0)

  const ndc = new THREE.Vector2()
  for (const sample of samples) {
    if (sample.x < 0 || sample.y < 0 || sample.x > viewport.width || sample.y > viewport.height) continue
    ndc.set(
      (sample.x / Math.max(viewport.width, 1)) * 2 - 1,
      -(sample.y / Math.max(viewport.height, 1)) * 2 + 1
    )
    raycaster.setFromCamera(ndc, camera)
    raycaster.firstHitOnly = !acceptHit
    const intersections = raycaster.intersectObjects(targets, false)
    const first = acceptHit ? intersections.find(acceptHit) : intersections[0]
    if (!first || first.object === target) continue
    raycaster.firstHitOnly = !acceptHit
    const targetIntersections = raycaster.intersectObject(target, false)
    const targetHit = acceptHit ? targetIntersections.find(acceptHit) : targetIntersections[0]
    if (!targetHit) continue
    const tolerance = Math.max(targetHit.distance * 1e-4, 0.02)
    if (first.distance < targetHit.distance - tolerance) return true
  }
  return false
}
