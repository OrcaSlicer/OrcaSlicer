import * as THREE from 'three'
import type { CameraViewFrame, ViewDirection } from '../camera/view.js'

export interface OrbitTargetControls {
  target: THREE.Vector3
  update(): unknown
}

interface RotationMomentum {
  x: number
  y: number
  time: number
  viewportHeight: number
}

/** Camera movement, framing, touch transforms, and orbit momentum. */
export class CameraNavigation {
  private momentum: RotationMomentum | null = null
  private readonly offset = new THREE.Vector3()
  private readonly right = new THREE.Vector3()
  private readonly up = new THREE.Vector3()
  private readonly translation = new THREE.Vector3()
  private readonly worldZ = new THREE.Vector3(0, 0, 1)

  constructor(
    private readonly camera: THREE.PerspectiveCamera,
    private readonly controls: OrbitTargetControls
  ) {}

  fit(root: THREE.Object3D): boolean {
    return this.fitBounds(new THREE.Box3().setFromObject(root))
  }

  fitBounds(box: THREE.Box3): boolean {
    if (box.isEmpty()) return false
    const center = box.getCenter(new THREE.Vector3())
    const sphere = box.getBoundingSphere(new THREE.Sphere())
    const distance = Math.max(sphere.radius / Math.sin(this.limitingHalfFov(this.camera.aspect)) * 1.06, 40)
    const direction = new THREE.Vector3(0.55, -1, 0.65).normalize()
    this.camera.position.copy(center).addScaledVector(direction, distance)
    this.controls.target.copy(center)
    this.controls.update()
    this.clearMomentum()
    return true
  }

  preserveFramingForAspect(previousAspect: number, nextAspect: number): void {
    if (!(previousAspect > 0) || !(nextAspect > 0) || Math.abs(previousAspect - nextAspect) < 1e-6) return
    const previousFov = this.limitingHalfFov(previousAspect)
    const nextFov = this.limitingHalfFov(nextAspect)
    const scale = Math.sin(previousFov) / Math.sin(nextFov)
    if (!Number.isFinite(scale) || Math.abs(scale - 1) < 1e-6) return
    const offset = this.offset.copy(this.camera.position).sub(this.controls.target).multiplyScalar(scale)
    this.camera.position.copy(this.controls.target).add(offset)
    this.camera.lookAt(this.controls.target)
    this.controls.update()
    this.clearMomentum()
  }

  setDirection(view: ViewDirection): void {
    const direction = new THREE.Vector3(...view).normalize()
    if (Math.abs(direction.dot(this.worldZ)) > 0.99999) {
      direction.y = -0.0001
      direction.normalize()
    }
    const distance = Math.max(this.camera.position.distanceTo(this.controls.target), 1)
    this.clearMomentum()
    this.camera.position.copy(this.controls.target).addScaledVector(direction, distance)
    this.camera.lookAt(this.controls.target)
    this.controls.update()
  }

  orbitByAngles(azimuth: number, elevation: number): void {
    this.clearMomentum()
    this.rotateByAngles(azimuth, elevation)
    this.controls.update()
  }

  rotateDrag(dxPx: number, dyPx: number, viewportHeight: number, now: number): void {
    const scale = (2 * Math.PI) / Math.max(viewportHeight, 1)
    this.rotateByAngles(dxPx * scale, dyPx * scale)
    this.momentum = { x: dxPx, y: dyPx, time: now, viewportHeight }
  }

  panDrag(dxPx: number, dyPx: number, viewportHeight: number): void {
    const worldPerPixel = this.worldPerPixel(
      this.camera.position.distanceTo(this.controls.target),
      viewportHeight
    )
    const right = this.right.set(1, 0, 0).applyQuaternion(this.camera.quaternion)
    const up = this.up.set(0, 1, 0).applyQuaternion(this.camera.quaternion)
    const move = this.translation.copy(right).multiplyScalar(-dxPx * worldPerPixel).addScaledVector(
      up,
      dyPx * worldPerPixel
    )
    this.camera.position.add(move)
    this.controls.target.add(move)
    this.clearMomentum()
  }

  transformTouch(
    panX: number,
    panY: number,
    zoomFactor: number,
    twist: number,
    viewportHeight: number
  ): void {
    this.panDrag(panX, panY, viewportHeight)
    if (Number.isFinite(zoomFactor) && zoomFactor > 0) this.zoom(zoomFactor)
    this.twist(twist)
    this.clearMomentum()
  }

  clearMomentum(): void { this.momentum = null }

  endGesture(canceled: boolean, now: number, staleAfterMs = 80): void {
    if (canceled || (this.momentum && now - this.momentum.time > staleAfterMs)) this.clearMomentum()
  }

  stepMomentum(blocked: boolean): void {
    if (!this.momentum || blocked) return
    const velocity = this.momentum
    velocity.x *= 0.92
    velocity.y *= 0.92
    if (Math.hypot(velocity.x, velocity.y) < 0.2) {
      this.clearMomentum()
      return
    }
    const scale = (2 * Math.PI) / Math.max(velocity.viewportHeight, 1)
    this.rotateByAngles(velocity.x * scale, velocity.y * scale)
  }

  worldPerPixel(distance: number, viewportHeight: number): number {
    return (2 * distance * Math.tan((this.camera.fov * Math.PI) / 360)) / Math.max(viewportHeight, 1)
  }

  frame(): CameraViewFrame {
    const direction = this.offset.copy(this.camera.position).sub(this.controls.target).normalize()
    const up = this.up.set(0, 1, 0).applyQuaternion(this.camera.quaternion).normalize()
    return { direction: [direction.x, direction.y, direction.z], up: [up.x, up.y, up.z] }
  }

  private limitingHalfFov(aspect: number): number {
    const vertical = THREE.MathUtils.degToRad(this.camera.fov * 0.5)
    const horizontal = Math.atan(Math.tan(vertical) * Math.max(aspect, 1e-4))
    return Math.max(Math.min(vertical, horizontal), 1e-4)
  }

  private rotateByAngles(azimuth: number, elevation: number): void {
    const offset = this.offset.copy(this.camera.position).sub(this.controls.target)
    const radius = offset.length()
    let theta = Math.atan2(offset.y, offset.x)
    let phi = Math.acos(Math.min(Math.max(offset.z / radius, -1), 1))
    theta -= azimuth
    phi = Math.min(Math.max(phi - elevation, 0.05), Math.PI - 0.05)
    offset.set(
      radius * Math.sin(phi) * Math.cos(theta),
      radius * Math.sin(phi) * Math.sin(theta),
      radius * Math.cos(phi)
    )
    this.camera.position.copy(this.controls.target).add(offset)
    this.camera.lookAt(this.controls.target)
  }

  private zoom(factor: number): void {
    const offset = this.offset.copy(this.camera.position).sub(this.controls.target)
    offset.setLength(Math.min(Math.max(offset.length() * factor, 8), 2500))
    this.camera.position.copy(this.controls.target).add(offset)
  }

  private twist(delta: number): void {
    if (delta === 0) return
    const offset = this.offset.copy(this.camera.position).sub(this.controls.target)
    offset.applyAxisAngle(this.worldZ, delta)
    this.camera.position.copy(this.controls.target).add(offset)
    this.camera.lookAt(this.controls.target)
  }
}
