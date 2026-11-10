import * as THREE from 'three'
import type { PrinterBuildPlate, PrinterPlatePoint } from '../printers/profiles.js'

export interface BuildPlateVisualStyle {
  thicknessMm: number
  topZ: number
  plateColor: THREE.ColorRepresentation
  edgeColor: THREE.ColorRepresentation
  printableOutlineColor: THREE.ColorRepresentation
  excludedColor: THREE.ColorRepresentation
  opacity: number
}

export const DEFAULT_BUILD_PLATE_STYLE: Readonly<BuildPlateVisualStyle> = {
  thicknessMm: 1.5,
  topZ: -0.14,
  plateColor: 0x74808d,
  edgeColor: 0x454d57,
  printableOutlineColor: 0x929dac,
  excludedColor: 0xef6b78,
  opacity: 0.88,
}

function shapeFromPoints(
  points: readonly PrinterPlatePoint[],
  holes: readonly (readonly PrinterPlatePoint[])[] = []
): THREE.Shape | null {
  if (points.length < 3) return null
  const shape = new THREE.Shape()
  shape.moveTo(points[0].x, points[0].y)
  for (let index = 1; index < points.length; index++) shape.lineTo(points[index].x, points[index].y)
  shape.closePath()
  for (const hole of holes) {
    if (hole.length < 3) continue
    const path = new THREE.Path()
    path.moveTo(hole[0].x, hole[0].y)
    for (let index = 1; index < hole.length; index++) path.lineTo(hole[index].x, hole[index].y)
    path.closePath()
    shape.holes.push(path)
  }
  return shape
}

function markHelper(object: THREE.Object3D, role: string): void {
  object.userData.strata = { role, export: false }
  object.raycast = () => {}
}

function addRegion(
  group: THREE.Group,
  points: readonly PrinterPlatePoint[],
  fill: THREE.ColorRepresentation,
  opacity: number,
  outline: THREE.ColorRepresentation,
  z: number,
  role: string
): void {
  const shape = shapeFromPoints(points)
  if (!shape) return
  const surface = new THREE.Mesh(
    new THREE.ShapeGeometry(shape),
    new THREE.MeshBasicMaterial({
      color: fill,
      transparent: true,
      opacity,
      side: THREE.DoubleSide,
      depthWrite: false,
    })
  )
  surface.position.z = z
  surface.renderOrder = -2
  markHelper(surface, role)
  const outlineGeometry = new THREE.BufferGeometry().setFromPoints([
    ...points.map((point) => new THREE.Vector3(point.x, point.y, z + 0.01)),
    new THREE.Vector3(points[0].x, points[0].y, z + 0.01),
  ])
  const edge = new THREE.Line(
    outlineGeometry,
    new THREE.LineBasicMaterial({ color: outline, transparent: true, opacity: 0.85 })
  )
  edge.renderOrder = -1
  markHelper(edge, `${role}-outline`)
  group.add(surface, edge)
}

function disposeObject(root: THREE.Object3D): void {
  root.traverse((object) => {
    const renderable = object as THREE.Mesh | THREE.Line
    renderable.geometry?.dispose()
    const materials = Array.isArray(renderable.material) ? renderable.material : [renderable.material]
    for (const material of materials) material?.dispose()
  })
}

/** Owned, non-exporting Three.js visualization for one Printer Target. */
export class BuildPlateVisual {
  readonly group = new THREE.Group()

  constructor(
    readonly plate: PrinterBuildPlate,
    style: Partial<BuildPlateVisualStyle> = {}
  ) {
    const resolved = { ...DEFAULT_BUILD_PLATE_STYLE, ...style }
    this.group.name = `${plate.label} build plate`
    this.group.userData.strata = {
      role: 'build-plate',
      export: false,
      printableHeight: plate.printableHeight,
    }

    const plateShape = shapeFromPoints(plate.visualOutline, plate.visualHoles)
    if (plateShape) {
      const geometry = new THREE.ExtrudeGeometry(plateShape, {
        depth: resolved.thicknessMm,
        bevelEnabled: false,
        curveSegments: 1,
      })
      geometry.translate(0, 0, resolved.topZ - resolved.thicknessMm)
      geometry.computeVertexNormals()
      const mesh = new THREE.Mesh(geometry, [
        new THREE.MeshStandardMaterial({
          color: resolved.plateColor,
          roughness: 0.86,
          metalness: 0.04,
          transparent: true,
          opacity: resolved.opacity,
          depthWrite: false,
          polygonOffset: true,
          polygonOffsetFactor: -2,
          polygonOffsetUnits: -2,
        }),
        new THREE.MeshStandardMaterial({ color: resolved.edgeColor, roughness: 0.88, metalness: 0.08 }),
      ])
      mesh.name = 'Physical build plate'
      mesh.renderOrder = -3
      markHelper(mesh, 'build-plate-solid')
      this.group.add(mesh)
    }

    addRegion(
      this.group,
      plate.points,
      resolved.plateColor,
      0,
      resolved.printableOutlineColor,
      resolved.topZ + 0.02,
      'printable-area'
    )
    for (const excluded of plate.excludedAreas) {
      addRegion(
        this.group,
        excluded,
        resolved.excludedColor,
        0.24,
        resolved.excludedColor,
        resolved.topZ + 0.06,
        'excluded-area'
      )
    }
    this.group.updateMatrixWorld(true)
  }

  dispose(): void {
    disposeObject(this.group)
    this.group.clear()
  }
}

export function translateBuildPlate(
  plate: PrinterBuildPlate,
  offset: PrinterPlatePoint
): PrinterBuildPlate {
  const translate = (point: PrinterPlatePoint): PrinterPlatePoint => ({
    x: point.x + offset.x,
    y: point.y + offset.y,
  })
  return {
    ...plate,
    points: plate.points.map(translate),
    excludedAreas: plate.excludedAreas.map((area) => area.map(translate)),
    visualOutline: plate.visualOutline.map(translate),
    visualHoles: plate.visualHoles.map((hole) => hole.map(translate)),
  }
}

export function centeredBuildPlate(plate: PrinterBuildPlate): PrinterBuildPlate {
  const xs = plate.points.map((point) => point.x)
  const ys = plate.points.map((point) => point.y)
  if (xs.length === 0 || ys.length === 0) return plate
  return translateBuildPlate(plate, {
    x: -(Math.min(...xs) + Math.max(...xs)) / 2,
    y: -(Math.min(...ys) + Math.max(...ys)) / 2,
  })
}
