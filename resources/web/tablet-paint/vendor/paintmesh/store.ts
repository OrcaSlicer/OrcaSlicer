import { reactive } from 'vue'
import { createDefaultWorkspace } from './core/workspace.ts'
import type { ImageProjectorFrame } from './core/image/projector.ts'
import type { ToolChangeCostEstimate } from './core/print/cost.ts'

export type Tool =
  | 'brush'
  | 'sphere'
  | 'triangle'
  | 'height'
  | 'fill'
  | 'region'
  | 'gap'
  | 'eraser'
  | 'lasso'
  | 'picker'
export type PointerMode = 'orbit' | 'paint' | 'assemble'
export type AssemblyTransformMode = 'translate' | 'rotate'
export type LayoutView = 'print' | 'assembly'
export type SymmetryAxis = 'off' | 'x' | 'y' | 'z'
export type FillMode = 'segment' | 'angle'
export type StrokeLock = 'off' | 'vertical' | 'horizontal'
export type PaintDepthMode = 'surface' | 'walls' | 'millimeters' | 'through'
export type ImageMappingMode = 'planar' | 'surface'
export type ImageOverlayKind = 'raster' | 'svg' | 'text'

export interface FilamentSlot {
  color: string
  label: string
}

/** Preview-only image layer projected onto meshes without requiring imported UVs. */
export interface ImageOverlay {
  id: number
  name: string
  url: string
  /** Embedded 3MF project asset path. */
  assetPath: string
  mimeType: string
  visible: boolean
  locked: boolean
  opacity: number
  scale: number
  rotationDeg: number
  offsetX: number
  offsetY: number
  /** Tile image outside its primary projector frame. */
  repeat: boolean
  /** Project onto back-facing surfaces with horizontal reflection. */
  mirror: boolean
  /** Natural source aspect ratio, used by direct-manipulation handles. */
  aspectRatio: number
  setId: number
  projector: ImageProjectorFrame
  /** Source stays vector through editing; rasterization happens during final paint bake. */
  kind?: ImageOverlayKind
  vectorSource?: string
  /** Planar projection or four-anchor surface coordinates (TL, TR, BR, BL). */
  mapping?: ImageMappingMode
  surfaceAnchors?: [Vec3Point, Vec3Point, Vec3Point, Vec3Point]
  showDistortion?: boolean
  surfacePreserveAspect?: boolean
  vectorText?: VectorTextStyle
}

export interface VectorTextStyle {
  text: string
  fontFamily: 'sans-serif' | 'serif' | 'monospace'
  fillColor: string
  strokeColor: string
  strokeWidth: number
  curved: boolean
  curve: number
  knockout: boolean
  effect: 'flat' | 'emboss' | 'deboss'
  effectDepthMm: number
}

export interface Vec3Point {
  x: number
  y: number
  z: number
}

export interface ImageScreenPoint {
  x: number
  y: number
}

export interface ImageScreenFrame {
  corners: [ImageScreenPoint, ImageScreenPoint, ImageScreenPoint, ImageScreenPoint]
  center: ImageScreenPoint
}

export interface ImageLayerSet {
  id: number
  name: string
  visible: boolean
}

export interface AssemblyTransform {
  positionMm: { x: number; y: number; z: number }
  rotationDeg: { x: number; y: number; z: number }
}

export interface AssemblyPose {
  id: number
  name: string
  transforms: number[][]
}

export const MAX_SLOTS = 32
export const DEFAULT_FIRST_FILAMENT_COLOR = '#f2f0e8'
export const DEFAULT_FILAMENT_PALETTE: readonly FilamentSlot[] = [
  { color: DEFAULT_FIRST_FILAMENT_COLOR, label: 'Generic PLA' },
  { color: '#e02423', label: 'Generic PLA' },
  { color: '#2850e0', label: 'Generic PLA' },
  { color: '#f4ee2a', label: 'Generic PLA' },
]

export function createDefaultFilamentPalette(): FilamentSlot[] {
  return DEFAULT_FILAMENT_PALETTE.map((slot) => ({ ...slot }))
}

export const store = reactive({
  // Layout is data-driven so future UI can move/reorder regions safely.
  workspace: createDefaultWorkspace(),
  workspaceCustomizationVisible: false,
  // Palette: index 0 = filament slot 1 (extruder 1)
  palette: createDefaultFilamentPalette(),
  activeSlot: 1, // 1-based filament slot

  tool: 'brush' as Tool,
  /**
   * Pointer mode governs mouse + touch. Apple Pencil always paints in paint
   * mode, but becomes a part-selection pointer in assembly mode.
   */
  mode: 'orbit' as PointerMode,
  brushRadiusPx: 28,
  sphereRadiusMm: 5,
  strokeLock: 'off' as StrokeLock,
  /** Keep each brush stroke inside first touched crease-bounded region. */
  colorInsideLines: false,
  colorInsideLinesMode: 'angle' as 'angle' | 'depth',
  colorInsideLinesThresholdDeg: 40,
  colorInsideLinesDepthMm: 1,
  heightRangeMm: 2,
  /** Live height-tool bounds. Editing either value pins band in world Z. */
  heightBandStartMm: null as number | null,
  heightBandEndMm: null as number | null,
  heightBandPinned: false,
  fillMode: 'segment' as FillMode,
  fillAngleDeg: 30,
  /** Crease sharpness that bounds a segment fill. */
  segmentAngleDeg: 40,
  /** Crease threshold for geometry-only smart region selection. */
  regionAngleDeg: 35,
  /** Apple Pencil pressure scales the brush footprint. */
  pressureSize: true,
  wireframe: false,
  symmetry: 'off' as SymmetryAxis,
  gapAreaMm2: 1,
  sectionView: false,
  sectionRatio: 0.5,

  imageOverlays: [] as ImageOverlay[],
  imageLayerSets: [] as ImageLayerSet[],
  activeImageOverlayId: null as number | null,
  activeImageLayerSetId: null as number | null,
  imageHandlesVisible: true,
  imageScreenFrames: {} as Record<number, ImageScreenFrame>,
  paintLayerName: 'Paint',
  paintLayerVisible: true,
  paintLayerLocked: false,

  // Export target. "keep-source" preserves imported 3MF machine settings.
  exportPrinterProfileId: 'keep-source',
  exportCustomPrinter: {
    name: '',
    model: '',
    width: 256,
    depth: 256,
    height: 256,
  },
  paintDepthMode: 'through' as PaintDepthMode,
  paintDepthWalls: 1,
  paintDepthMm: 0.4,

  // Persistent project pose. Clean exports keep original print transforms.
  layoutView: 'print' as LayoutView,
  assemblyTransformMode: 'translate' as AssemblyTransformMode,
  assemblySelectedInstance: null as number | null,
  assemblySnap: true,
  assemblyGuides: true,
  assemblyGuideSnap: true,
  assemblyGhost: false,
  assemblyLockedInstances: [] as number[],
  assemblyTransform: {
    positionMm: { x: 0, y: 0, z: 0 },
    rotationDeg: { x: 0, y: 0, z: 0 },
  } as AssemblyTransform,
  assemblyPoses: [] as AssemblyPose[],
  activeAssemblyPoseId: null as number | null,
  assemblyExplode: 0,
  assemblyContinuityMessage: null as string | null,
  assemblyRegistrationMarks: false,
  assemblyPhysics: false,
  assemblyPlaceOnFace: false,

  printRealityOpen: false,
  printRealityMode: 'current' as 'original' | 'current' | 'slicer' | 'physical',
  toolCostEstimate: null as ToolChangeCostEstimate | null,

  // Document state
  fileName: null as string | null,
  plateLabels: [] as string[],
  activePlate: 0,
  instanceOptions: [] as { index: number; label: string }[],
  activeInstance: 'all' as number | 'all',
  /** Instances protected from every paint tool and object-level recolor. */
  paintLockedInstances: [] as number[],
  triangleCount: 0,
  subdividedCount: 0,

  busy: false,
  busyMessage: '',
  error: null as string | null,
  documentDirty: false,
  canUndo: false,
  canRedo: false,

})
