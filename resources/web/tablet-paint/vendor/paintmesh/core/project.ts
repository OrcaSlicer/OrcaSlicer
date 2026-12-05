import type { ImageProjectorFrame, Vec3Like } from './image/projector.ts'
import type { VectorTextStyle } from '../store.ts'
import { MAX_COMPOSITED_IMAGE_LAYERS } from './image/layers.ts'

export const PAINTMESH_PROJECT_PATH = 'Metadata/paintmesh/project.json'
export const PAINTMESH_PROJECT_PREFIX = 'Metadata/paintmesh/'
export const PAINTMESH_IMAGE_PREFIX = `${PAINTMESH_PROJECT_PREFIX}images/`

export interface PaintMeshPaletteEntry {
  color: string
  label: string
}

export interface PaintMeshImageLayerSetData {
  id: number
  name: string
  visible: boolean
}

export interface PaintMeshImageOverlayData {
  id: number
  name: string
  assetPath: string
  mimeType: string
  visible: boolean
  /** Added after project v1 shipped; absent means unlocked. */
  locked?: boolean
  opacity: number
  scale: number
  rotationDeg: number
  offsetX: number
  offsetY: number
  repeat: boolean
  mirror: boolean
  aspectRatio: number
  setId: number
  projector: ImageProjectorFrame
  kind?: 'raster' | 'svg' | 'text'
  vectorSource?: string
  mapping?: 'planar' | 'surface'
  surfaceAnchors?: [Vec3Like, Vec3Like, Vec3Like, Vec3Like]
  showDistortion?: boolean
  surfacePreserveAspect?: boolean
  vectorText?: VectorTextStyle
}

export interface PaintMeshAssemblyPoseData {
  id: number
  name: string
  transforms: number[][]
}

export interface PaintMeshProjectData {
  version: 1
  layoutView: 'print' | 'assembly'
  assemblyTransforms: number[][]
  lockedInstances: number[]
  /** Added after project v1 shipped; absent means every object is paintable. */
  paintLockedInstances?: number[]
  /** Added after project v1 shipped; absent means enabled. */
  assemblyGuides?: boolean
  /** Added after project v1 shipped; absent means enabled. */
  assemblyGuideSnap?: boolean
  assemblyRegistrationMarks?: boolean
  assemblyPoses?: PaintMeshAssemblyPoseData[]
  activeAssemblyPoseId?: number | null
  paintDepth?: {
    mode: 'surface' | 'walls' | 'millimeters' | 'through'
    walls: number
    millimeters: number
  }
  palette: PaintMeshPaletteEntry[]
  /** Added after project v1 shipped; absent uses defaults. */
  paintLayer?: {
    name: string
    visible: boolean
    locked: boolean
  }
  imageLayerSets: PaintMeshImageLayerSetData[]
  imageOverlays: PaintMeshImageOverlayData[]
}

const textDecoder = new TextDecoder()
const textEncoder = new TextEncoder()
const MAX_PROJECT_INSTANCES = 100_000
const MAX_PROJECT_POSES = 100
const MAX_PROJECT_LAYER_SETS = 100
const MAX_TEXT_LENGTH = 4096
const MAX_VECTOR_SOURCE_LENGTH = 4 * 1024 * 1024
const MAX_COORDINATE = 10_000_000

function finiteMatrix(value: unknown): value is number[] {
  return Array.isArray(value) && value.length === 16 && value.every(
    (entry) => typeof entry === 'number' && Number.isFinite(entry) && Math.abs(entry) <= MAX_COORDINATE
  )
}

function record(value: unknown): value is Record<string, unknown> {
  return typeof value === 'object' && value !== null
}

function finiteNumber(value: unknown): value is number {
  return typeof value === 'number' && Number.isFinite(value)
}

function positiveSafeInteger(value: unknown): value is number {
  return typeof value === 'number' && Number.isSafeInteger(value) && value > 0
}

function vector(value: unknown): value is Vec3Like {
  return record(value) && finiteNumber(value.x) && Math.abs(value.x) <= MAX_COORDINATE &&
    finiteNumber(value.y) && Math.abs(value.y) <= MAX_COORDINATE &&
    finiteNumber(value.z) && Math.abs(value.z) <= MAX_COORDINATE
}

function projector(value: unknown): value is ImageProjectorFrame {
  return record(value) && vector(value.center) && vector(value.right) && vector(value.up) &&
    vector(value.direction) && finiteNumber(value.size) && value.size > 0 && value.size <= MAX_COORDINATE
}

function paletteEntry(value: unknown): value is PaintMeshPaletteEntry {
  return record(value) && typeof value.color === 'string' && /^#[0-9a-f]{6}$/i.test(value.color) &&
    typeof value.label === 'string' && value.label.length <= 200
}

function layerSet(value: unknown): value is PaintMeshImageLayerSetData {
  return record(value) && positiveSafeInteger(value.id) &&
    typeof value.name === 'string' && value.name.length <= 200 &&
    typeof value.visible === 'boolean'
}

function imageOverlay(value: unknown): value is PaintMeshImageOverlayData {
  if (!record(value)) return false
  return positiveSafeInteger(value.id) && positiveSafeInteger(value.setId) &&
    typeof value.name === 'string' && value.name.length <= 200 &&
    typeof value.assetPath === 'string' && value.assetPath.length <= MAX_TEXT_LENGTH &&
    value.assetPath.startsWith(PAINTMESH_IMAGE_PREFIX) && !value.assetPath.includes('..') &&
    typeof value.mimeType === 'string' && value.mimeType.length <= 200 &&
    typeof value.visible === 'boolean' &&
    (value.locked === undefined || typeof value.locked === 'boolean') &&
    typeof value.repeat === 'boolean' &&
    typeof value.mirror === 'boolean' && finiteNumber(value.opacity) && value.opacity >= 0 && value.opacity <= 1 &&
    finiteNumber(value.scale) && value.scale > 0 && value.scale <= 10_000 &&
    finiteNumber(value.rotationDeg) && Math.abs(value.rotationDeg) <= MAX_COORDINATE &&
    finiteNumber(value.offsetX) && Math.abs(value.offsetX) <= MAX_COORDINATE &&
    finiteNumber(value.offsetY) && Math.abs(value.offsetY) <= MAX_COORDINATE &&
    finiteNumber(value.aspectRatio) && value.aspectRatio > 0 && value.aspectRatio <= 10_000 &&
    projector(value.projector) &&
    (value.kind === undefined || value.kind === 'raster' || value.kind === 'svg' || value.kind === 'text') &&
    (value.vectorSource === undefined || (
      typeof value.vectorSource === 'string' && value.vectorSource.length <= MAX_VECTOR_SOURCE_LENGTH
    )) &&
    (value.mapping === undefined || value.mapping === 'planar' || value.mapping === 'surface') &&
    (value.showDistortion === undefined || typeof value.showDistortion === 'boolean') &&
    (value.surfacePreserveAspect === undefined || typeof value.surfacePreserveAspect === 'boolean') &&
    (value.vectorText === undefined || record(value.vectorText)) &&
    (value.surfaceAnchors === undefined || (
      Array.isArray(value.surfaceAnchors) && value.surfaceAnchors.length === 4 && value.surfaceAnchors.every(vector)
    ))
}

function assemblyPose(value: unknown): value is PaintMeshAssemblyPoseData {
  return record(value) && positiveSafeInteger(value.id) &&
    typeof value.name === 'string' && value.name.length <= 200 &&
    Array.isArray(value.transforms) && value.transforms.length <= MAX_PROJECT_INSTANCES &&
    value.transforms.every(finiteMatrix)
}

function uniqueById<T extends { id: number }>(values: T[]): T[] {
  const seen = new Set<number>()
  return values.filter((value) => {
    if (seen.has(value.id)) return false
    seen.add(value.id)
    return true
  })
}

/** Read PaintMesh-only state. Other slicers safely ignore this metadata. */
export function readPaintMeshProject(
  archive: Map<string, Uint8Array>
): PaintMeshProjectData | null {
  const path = [...archive.keys()].find(
    (candidate) => candidate.toLowerCase() === PAINTMESH_PROJECT_PATH.toLowerCase()
  )
  if (!path) return null
  try {
    const value = JSON.parse(textDecoder.decode(archive.get(path)!)) as Partial<PaintMeshProjectData>
    if (value.version !== 1) return null
    if (
      !Array.isArray(value.assemblyTransforms) ||
      value.assemblyTransforms.length > MAX_PROJECT_INSTANCES ||
      !value.assemblyTransforms.every(finiteMatrix)
    ) return null
    if (
      !Array.isArray(value.lockedInstances) ||
      !Array.isArray(value.palette) ||
      !Array.isArray(value.imageLayerSets) ||
      !Array.isArray(value.imageOverlays)
    ) {
      return null
    }
    return {
      version: 1,
      layoutView: value.layoutView === 'assembly' ? 'assembly' : 'print',
      assemblyTransforms: value.assemblyTransforms.map((matrix) => matrix.slice()),
      lockedInstances: value.lockedInstances.filter(
        (index): index is number => Number.isSafeInteger(index) && index >= 0 && index < MAX_PROJECT_INSTANCES
      ).slice(0, MAX_PROJECT_INSTANCES),
      paintLockedInstances: Array.isArray(value.paintLockedInstances)
        ? [...new Set(value.paintLockedInstances.filter(
            (index): index is number => Number.isSafeInteger(index) && index >= 0 && index < MAX_PROJECT_INSTANCES
          ))].slice(0, MAX_PROJECT_INSTANCES)
        : undefined,
      assemblyGuides: typeof value.assemblyGuides === 'boolean' ? value.assemblyGuides : undefined,
      assemblyGuideSnap: typeof value.assemblyGuideSnap === 'boolean' ? value.assemblyGuideSnap : undefined,
      assemblyRegistrationMarks: typeof value.assemblyRegistrationMarks === 'boolean'
        ? value.assemblyRegistrationMarks
        : undefined,
      assemblyPoses: Array.isArray(value.assemblyPoses)
        ? uniqueById(value.assemblyPoses.filter(assemblyPose)).slice(0, MAX_PROJECT_POSES).map((pose) => ({
            id: pose.id,
            name: pose.name,
            transforms: pose.transforms.map((matrix) => matrix.slice()),
          }))
        : undefined,
      activeAssemblyPoseId: Number.isInteger(value.activeAssemblyPoseId)
        ? value.activeAssemblyPoseId as number
        : null,
      paintDepth: record(value.paintDepth) &&
        (value.paintDepth.mode === 'surface' || value.paintDepth.mode === 'walls' ||
          value.paintDepth.mode === 'millimeters' || value.paintDepth.mode === 'through') &&
        finiteNumber(value.paintDepth.walls) && finiteNumber(value.paintDepth.millimeters)
        ? {
            mode: value.paintDepth.mode,
            walls: value.paintDepth.walls,
            millimeters: value.paintDepth.millimeters,
          }
        : undefined,
      palette: value.palette.filter(paletteEntry).slice(0, 32),
      paintLayer: record(value.paintLayer) && typeof value.paintLayer.name === 'string' &&
        typeof value.paintLayer.visible === 'boolean' && typeof value.paintLayer.locked === 'boolean'
        ? {
            name: value.paintLayer.name,
            visible: value.paintLayer.visible,
            locked: value.paintLayer.locked,
          }
        : undefined,
      imageLayerSets: uniqueById(value.imageLayerSets.filter(layerSet)).slice(0, MAX_PROJECT_LAYER_SETS),
      imageOverlays: uniqueById(value.imageOverlays.filter(imageOverlay)).slice(0, MAX_COMPOSITED_IMAGE_LAYERS),
    }
  } catch {
    return null
  }
}

export function encodePaintMeshProject(project: PaintMeshProjectData): Uint8Array {
  return textEncoder.encode(JSON.stringify(project, null, 2))
}

export function paintMeshProjectFileName(originalName: string): string {
  const base = originalName.replace(/(?:-painted|-project)?\.(3mf|stl)$/i, '')
  return `${base}-project.3mf`
}

export function paintMeshImagePath(id: number, name: string): string {
  const extension = name.match(/\.([a-z0-9]{2,5})$/i)?.[1]?.toLowerCase() ?? 'bin'
  return `${PAINTMESH_IMAGE_PREFIX}${id}.${extension}`
}
