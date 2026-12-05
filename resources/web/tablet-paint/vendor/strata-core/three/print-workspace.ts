import * as THREE from 'three'
import { CommandHistory } from '../history.js'
import {
  printerBuildPlate,
  printerPlateFit,
  type PrinterBuildPlate,
  type PrinterProfile,
  type PrinterPlateFitReport,
} from '../printers/profiles.js'
import { dropObjectToBuildPlate, layObjectFaceOnBuildPlate } from '../space/transforms.js'
import { BuildPlateVisual, centeredBuildPlate, type BuildPlateVisualStyle } from './build-plate-visual.js'

export type PrintSpaceOrigin = 'profile' | 'centered'
export type PrintWorkspaceHistoryScope = 'parts' | 'printer'

export interface PrintWorkspaceOptions {
  printer?: PrinterProfile | null
  origin?: PrintSpaceOrigin
  plateStyle?: Partial<BuildPlateVisualStyle>
  history?: CommandHistory<PrintWorkspaceHistoryScope>
}

export interface PrintPart {
  id: string
  object: THREE.Object3D
}

interface TransformSnapshot {
  position: [number, number, number]
  quaternion: [number, number, number, number]
  scale: [number, number, number]
}

function snapshot(object: THREE.Object3D): TransformSnapshot {
  return {
    position: object.position.toArray(),
    quaternion: object.quaternion.toArray(),
    scale: object.scale.toArray(),
  }
}

function restore(object: THREE.Object3D, state: TransformSnapshot): void {
  object.position.fromArray(state.position)
  object.quaternion.fromArray(state.quaternion)
  object.scale.fromArray(state.scale)
  object.updateMatrix()
  object.updateMatrixWorld(true)
}

function sameTransform(a: TransformSnapshot, b: TransformSnapshot): boolean {
  return [...a.position, ...a.quaternion, ...a.scale].every((value, index) =>
    Math.abs(value - [...b.position, ...b.quaternion, ...b.scale][index]) < 1e-9
  )
}

function plateCenter(plate: PrinterBuildPlate): { x: number; y: number } {
  const xs = plate.points.map((point) => point.x)
  const ys = plate.points.map((point) => point.y)
  return {
    x: (Math.min(...xs) + Math.max(...xs)) / 2,
    y: (Math.min(...ys) + Math.max(...ys)) / 2,
  }
}

/**
 * The world bounds of everything under `object` that will actually be printed.
 *
 * `Box3.setFromObject` measures every descendant it can reach, and that is the
 * wrong question to ask of a build plate. A tool is not a piece: geometry
 * marked `strata.export === false` is subtracted from the model or is scenery,
 * and geometry marked `strata.hidden` is left out of the file. Neither can push
 * a print off the plate, so neither is measured — otherwise an export is
 * blocked over something nobody prints, and the message names a plate that
 * every printed part fits on comfortably.
 *
 * `visible` is deliberately not the test. A view that puts its cutting tools
 * away and a view that shows them assembled would then disagree about whether
 * the same model fits, and the plate answer has to be the same in both.
 */
function plateBounds(object: THREE.Object3D) {
  object.parent?.updateMatrixWorld(true)
  object.updateMatrixWorld(true)
  const bounds = new THREE.Box3()
  const measure = (node: THREE.Object3D): void => {
    const strata = node.userData.strata as { export?: boolean; hidden?: boolean } | undefined
    if (strata?.export === false || strata?.hidden === true) return
    // Mirrors three's own test, which is for a `geometry` property rather than
    // for Mesh: points and lines carry one too and take up the same room.
    const geometry = (node as Partial<THREE.Mesh>).geometry
    if (geometry) {
      if (geometry.boundingBox === null) geometry.computeBoundingBox()
      if (geometry.boundingBox) {
        bounds.union(geometry.boundingBox.clone().applyMatrix4(node.matrixWorld))
      }
    }
    node.children.forEach(measure)
  }
  measure(object)
  if (bounds.isEmpty()) return null
  return {
    minX: bounds.min.x,
    minY: bounds.min.y,
    minZ: bounds.min.z,
    maxX: bounds.max.x,
    maxY: bounds.max.y,
    maxZ: bounds.max.z,
  }
}

/** Reusable Print Space root: printer, plate, parts, placement, fit, history. */
export class PrintWorkspace {
  readonly root = new THREE.Group()
  readonly plateRoot = new THREE.Group()
  readonly partsRoot = new THREE.Group()
  readonly history: CommandHistory<PrintWorkspaceHistoryScope>

  /** Where the plate's coordinates start. A second workspace showing the same
   * parts — an export preview, say — has to be built the same way or the parts
   * land in the corner of its plate. */
  readonly origin: PrintSpaceOrigin
  readonly plateStyle: Partial<BuildPlateVisualStyle>
  private readonly partRecords = new Map<string, PrintPart>()
  private visual: BuildPlateVisual | null = null
  private printerProfile: PrinterProfile | null = null
  private buildPlate: PrinterBuildPlate
  private selectedPartId: string | null = null

  constructor(options: PrintWorkspaceOptions = {}) {
    this.origin = options.origin ?? 'profile'
    this.plateStyle = options.plateStyle ?? {}
    this.history = options.history ?? new CommandHistory<PrintWorkspaceHistoryScope>()
    this.root.name = 'Strata Print Space'
    this.plateRoot.name = 'Build plate helpers'
    this.partsRoot.name = 'Print Parts'
    this.plateRoot.userData.strata = { role: 'build-plate-root', export: false }
    this.partsRoot.userData.strata = { role: 'print-parts', export: true }
    this.root.add(this.plateRoot, this.partsRoot)
    this.buildPlate = printerBuildPlate(options.printer ?? null)
    this.setPrinter(options.printer ?? null, false)
  }

  get printer(): PrinterProfile | null { return this.printerProfile }
  get plate(): PrinterBuildPlate { return this.buildPlate }
  get selectedId(): string | null { return this.selectedPartId }
  get selected(): PrintPart | null {
    return this.selectedPartId ? this.partRecords.get(this.selectedPartId) ?? null : null
  }
  get parts(): readonly PrintPart[] { return [...this.partRecords.values()] }

  setPrinter(profile: PrinterProfile | null, clearHistory = true): void {
    this.printerProfile = profile
    const source = printerBuildPlate(profile)
    this.buildPlate = this.origin === 'centered' ? centeredBuildPlate(source) : source
    if (this.visual) {
      this.plateRoot.remove(this.visual.group)
      this.visual.dispose()
    }
    this.visual = new BuildPlateVisual(this.buildPlate, this.plateStyle)
    this.plateRoot.add(this.visual.group)
    if (clearHistory) this.history.clear()
  }

  addPart(object: THREE.Object3D, id = object.uuid): PrintPart {
    if (this.partRecords.has(id)) throw new Error(`Print Part already exists: ${id}`)
    object.userData.strata = { ...(object.userData.strata ?? {}), role: 'print-part', id, export: true }
    const part = { id, object }
    this.partRecords.set(id, part)
    this.partsRoot.add(object)
    return part
  }

  removePart(id: string): THREE.Object3D | null {
    const part = this.partRecords.get(id)
    if (!part) return null
    this.partRecords.delete(id)
    this.partsRoot.remove(part.object)
    if (this.selectedPartId === id) this.selectedPartId = null
    return part.object
  }

  select(id: string | null): PrintPart | null {
    if (id === null) {
      this.selectedPartId = null
      return null
    }
    const part = this.partRecords.get(id) ?? null
    this.selectedPartId = part?.id ?? null
    return part
  }

  part(id: string): PrintPart | null { return this.partRecords.get(id) ?? null }

  fit(id: string): PrinterPlateFitReport | null {
    const part = this.partRecords.get(id)
    const bounds = part ? plateBounds(part.object) : null
    return bounds ? printerPlateFit(this.buildPlate, bounds) : null
  }

  fitAll(): PrinterPlateFitReport | null {
    const bounds = plateBounds(this.partsRoot)
    return bounds ? printerPlateFit(this.buildPlate, bounds) : null
  }

  dropToPlate(partOrId: string | THREE.Object3D): boolean {
    const object = this.resolveObject(partOrId)
    return object ? this.transform('Drop to plate', object, () => dropObjectToBuildPlate(object)) : false
  }

  layFaceFlat(partOrId: string | THREE.Object3D, faceNormalWorld: THREE.Vector3): boolean {
    const object = this.resolveObject(partOrId)
    return object
      ? this.transform('Lay face flat', object, () => layObjectFaceOnBuildPlate(object, faceNormalWorld))
      : false
  }

  centerOnPlate(partOrId: string | THREE.Object3D): boolean {
    const object = this.resolveObject(partOrId)
    if (!object) return false
    return this.transform('Center on plate', object, () => {
      const bounds = new THREE.Box3().setFromObject(object)
      if (bounds.isEmpty()) return false
      const center = plateCenter(this.buildPlate)
      const objectCenter = bounds.getCenter(new THREE.Vector3())
      const worldPosition = object.getWorldPosition(new THREE.Vector3())
      worldPosition.x += center.x - objectCenter.x
      worldPosition.y += center.y - objectCenter.y
      object.position.copy(object.parent?.worldToLocal(worldPosition) ?? worldPosition)
      object.updateMatrix()
      object.updateMatrixWorld(true)
      return true
    })
  }

  transform(
    label: string,
    object: THREE.Object3D,
    operation: () => boolean,
    scope: PrintWorkspaceHistoryScope = 'parts'
  ): boolean {
    const before = snapshot(object)
    if (!operation()) return false
    const after = snapshot(object)
    if (sameTransform(before, after)) return false
    this.history.push({
      label,
      scope,
      undo: () => restore(object, before),
      redo: () => restore(object, after),
    })
    return true
  }

  dispose(): void {
    this.visual?.dispose()
    this.visual = null
    this.history.clear()
    this.partRecords.clear()
    this.root.removeFromParent()
    this.root.clear()
  }

  private resolveObject(partOrId: string | THREE.Object3D): THREE.Object3D | null {
    return typeof partOrId === 'string' ? this.partRecords.get(partOrId)?.object ?? null : partOrId
  }
}
