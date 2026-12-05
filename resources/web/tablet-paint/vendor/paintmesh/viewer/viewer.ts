import * as THREE from 'three'
import { OrbitControls } from 'three/examples/jsm/controls/OrbitControls.js'
import { TransformControls } from 'three/examples/jsm/controls/TransformControls.js'
import { LineMaterial } from 'three/examples/jsm/lines/LineMaterial.js'
import { LineSegments2 } from 'three/examples/jsm/lines/LineSegments2.js'
import { LineSegmentsGeometry } from 'three/examples/jsm/lines/LineSegmentsGeometry.js'
import { MeshBVH, acceleratedRaycast, computeBoundsTree, disposeBoundsTree } from 'three-mesh-bvh'
import type { Document3MF, PaintState } from '../core/types.ts'
import type { AdaptiveTriangle, AdaptivePoint } from '../core/paint/adaptive.ts'
import {
  adaptiveLeafPathAtPoint,
  adaptiveSlotAtPoint,
  paintAdaptiveNode,
  paintOcclusionAwareNode,
  paintNodeFromState,
  repaintAdaptiveLeaves,
  stateFromPaintNode,
} from '../core/paint/adaptive.ts'
import {
  buildAdjacency,
  computeFaceNormals,
  selectCreaseRegion,
  selectAdaptiveFillRegion,
  type AdaptiveFillFacet,
  type AdaptiveFillRegion,
} from '../core/paint/fill.ts'
import { statesEqual } from '../core/paint/history.ts'
import {
  AUTO_CONTACT_SNAP_DISTANCE_MM,
  AUTO_FACE_LINE_SNAP_DISTANCE_MM,
  findContactSnap,
  findFaceLineSnap,
} from '../core/assembly/snap.ts'
import { assemblyPointerIntent } from '../core/assembly/input.ts'
import {
  isObjectSelectionTap,
  pointerCameraMode,
  touchCameraMode,
  type PointerCameraMode,
} from '../core/camera-input.ts'
import { instanceEmphasis, instanceParticipatesInFocusedPaint } from '../core/instance-emphasis.ts'
import {
  viewOrientationVector,
  type ViewOrientation,
} from '../core/view-orientation.ts'
import type { CameraViewFrame, ViewDirection } from '../core/view-compass.ts'
import {
  assemblyCollisionCorrection,
  dominantCollisionNormal,
  hasPhysicsCorrection,
  resolveLinearImpact,
} from '../core/assembly/physics.ts'
import { layObjectFaceOnBuildPlate } from '../core/assembly/place-on-face.ts'
import { buildFaceHighlightRegion } from '../core/assembly/face-highlight.ts'
import { applyImageSetVisibility, MAX_COMPOSITED_IMAGE_LAYERS } from '../core/image/layers.ts'
import { BrushVisibilityCache, brushTouchesCompetingSurface } from './brush-occlusion.ts'
import { CameraNavigation } from './camera-navigation.ts'
import {
  circleTriangleCoverage,
  createSurfaceBrushFrame,
  maxBrushTriangleEdge,
  pointInBrushTriangle,
  projectWorldPointToSurfaceBrush,
  type SurfaceBrushFrame,
} from './surface-brush.ts'
import { drainPaintFrame, enqueuePaintSegment, type PaintSample } from './paint-scheduling.ts'
import { ProjectedImageOcclusion } from './projected-image-occlusion.ts'
import { ProjectedImageVisibility, type ProjectionBlocker } from './projected-image-visibility.ts'
import { AdaptivePaintRenderer } from './adaptive-paint-renderer.ts'
import { collectHeightPaintUpdates } from '../core/paint/height-targets.ts'
import { ColorInsideLinesStroke } from '../core/paint/inside-lines.ts'
import {
  effectiveImageProjector,
  projectorCorners,
  type EffectiveImageProjector,
  type ImageProjectorFrame,
} from '../core/image/projector.ts'
import { depthMapPointVisible } from '../core/image/depth-map.ts'
import type {
  AssemblyTransform,
  ImageLayerSet,
  ImageOverlay,
  ImageScreenFrame,
  LayoutView,
} from '../store.ts'
import type { ImageBakeInstance } from '../core/image/bake.ts'

THREE.BufferGeometry.prototype.computeBoundsTree = computeBoundsTree
THREE.BufferGeometry.prototype.disposeBoundsTree = disposeBoundsTree
THREE.Mesh.prototype.raycast = acceleratedRaycast

export interface ViewerSettings {
  tool: 'brush' | 'sphere' | 'triangle' | 'height' | 'fill' | 'region' | 'gap' | 'eraser' | 'lasso' | 'picker'
  mode: 'orbit' | 'paint' | 'assemble'
  brushRadiusPx: number
  sphereRadiusMm: number
  activeSlot: number
  /** Constrain a dragged brush path to one screen-space axis. */
  strokeLock: 'off' | 'vertical' | 'horizontal'
  /** Lock brush/eraser stroke to first crease-bounded surface region. */
  colorInsideLines: boolean
  colorInsideLinesMode: 'angle' | 'depth'
  colorInsideLinesThresholdDeg: number
  colorInsideLinesDepthMm: number
  /** World-space Z band painted by the height-range tool. */
  heightRangeMm: number
  /** Exact world-space height bounds; used when heightBandPinned is true. */
  heightBandStartMm: number | null
  heightBandEndMm: number | null
  heightBandPinned: boolean
  /** 'segment' stops the fill at creases; 'angle' at the cumulative normal limit. */
  fillMode: 'segment' | 'angle'
  fillAngleDeg: number
  /** Dihedral above which a segment fill treats an edge as a hard boundary. */
  segmentAngleDeg: number
  /** Dihedral threshold for geometry-only smart region selection. */
  regionAngleDeg: number
  /** Pen pressure scales the brush radius (pen strokes only). */
  pressureSize: boolean
  activeInstance: number | 'all'
  /** Instances that remain visible/occluding but reject every paint tool. */
  paintLockedInstances: readonly number[]
  /** Color the current tool will leave behind (base color for the eraser). */
  activeColor: string
  /** Mirror painting across this axis of each mesh's bounding-box center. */
  symmetry: 'off' | 'x' | 'y' | 'z'
}

export interface ViewerHooks {
  paintMaxDepth?(mesh: number, triangle: number): number
  settings(): ViewerSettings
  onStrokeStart(): void
  /** Called with the mesh index and triangle indices the pointer selected. */
  onPaintTriangles(meshIndex: number, tris: number[]): void
  /** Adaptive brush updates, one state per original source facet. */
  onPaintStates(meshIndex: number, updates: { tri: number; state: PaintState | null }[]): void
  onStrokeEnd(): void
  /** Eyedropper sample — no stroke hooks fire around it. */
  onPickColor(meshIndex: number, tri: number, adaptiveSlot?: number): void
  /** Stable key of a triangle's current paint; fill will not cross a key change. */
  paintKey(meshIndex: number, tri: number): string
  paintState(meshIndex: number, tri: number): PaintState | null
  colorForState(state: PaintState | null): string
  /** Temporary assembly selection changed in 3D view. */
  onAssemblySelection(instanceIndex: number | null): void
  /** Object selected from Paint workspace's Select/Camera tool. */
  onObjectSelection(instanceIndex: number): void
  /** Selected part moved through gizmo, snapping, reset, or numeric entry. */
  onAssemblyTransform(transform: AssemblyTransform): void
  /** Gizmo gesture boundaries, used to make one undo command per drag. */
  onAssemblyEditStart(): void
  onAssemblyEditEnd(label?: string): void
  /** One-shot place-on-face operation completed; return assembly tool to Move. */
  onAssemblyPlaceOnFaceComplete(): void
  /** Screen-space corners for direct manipulation of actual projector bounds. */
  onImageScreenFrames(frames: Record<number, ImageScreenFrame>): void
  /** Live height-tool bounds for numeric controls. Nulls mean no active preview. */
  onHeightPreview(startMm: number | null, endMm: number | null): void
  /** Current orbit frame for synchronized orientation-cube rendering. */
  onCameraView(frame: CameraViewFrame): void
}

export interface AssemblyState {
  enabled: boolean
  transformMode: 'translate' | 'rotate'
  snap: boolean
  guides: boolean
  guideSnap: boolean
  ghost: boolean
  lockedInstances: readonly number[]
  registrationMarks?: boolean
  physics?: boolean
  placeOnFace?: boolean
}

interface PhysicsGrabState {
  pointerId: number
  handle: THREE.Group
  localPoint: THREE.Vector3
  target: THREE.Vector3
  dragPlane: THREE.Plane
  linearVelocity: THREE.Vector3
  angularVelocity: THREE.Vector3
  lastTime: number
}

interface PhysicsFallState {
  handle: THREE.Group
  velocity: THREE.Vector3
  angularVelocity: THREE.Vector3
  colliderPoints: THREE.Vector3[]
  lastTime: number
  stableFrames: number
  age: number
}

export interface GapPatch {
  meshIndex: number
  tris: number[]
  /** Triangle whose current paint should replace the tiny patch. */
  neighborTri: number
}

/** Ray-crossing test against a closed loop of screen points. */
function pointInPolygon(x: number, y: number, poly: { x: number; y: number }[]): boolean {
  let inside = false
  for (let i = 0, j = poly.length - 1; i < poly.length; j = i++) {
    const yi = poly[i].y
    const yj = poly[j].y
    if (yi > y !== yj > y) {
      const t = (y - yi) / (yj - yi)
      if (x < poly[i].x + t * (poly[j].x - poly[i].x)) inside = !inside
    }
  }
  return inside
}

interface ScreenPoint {
  x: number
  y: number
}

interface BrushCandidate {
  tri: number
  triangle: AdaptiveTriangle
  surface: [ScreenPoint, ScreenPoint, ScreenPoint]
  coverage: 'inside' | 'boundary'
  maxEdge: number
}

interface MeshEntry {
  meshIndex: number
  triCount: number
  geometry: THREE.BufferGeometry
  colorAttr: THREE.BufferAttribute
  bvh: MeshBVH
  sourcePositions: Float32Array
  sourceIndices: Uint32Array
  adjacency: Int32Array
  faceNormals: Float32Array
  centroids: Float32Array
  /** Reused brush BFS marks. Avoids allocating/zeroing one array per stamp. */
  brushVisitMarks: Uint16Array
  brushVisitId: number
  instances: THREE.Mesh[]
  /** Mesh-local bounding-box center, the symmetry plane origin. */
  bboxCenter: THREE.Vector3
  /** Lazy per-axis triangle mirror maps (-1 = no counterpart found). */
  mirrorMaps: Map<'x' | 'y' | 'z', Int32Array>
  /** Lazy per-triangle ambient occlusion, 0 (open) .. 1 (buried). */
  ao?: Float32Array
  /** ao values sorted ascending, for quantile -> cutoff lookups. */
  aoSorted?: Float32Array
  /** Lazy per-triangle max dihedral angle with neighbors, degrees. */
  edgeAngle?: Float32Array
}

interface FillPreview {
  entry: MeshEntry
  seed: number
  seedPath: string
  signature: string
  geometry: THREE.BufferGeometry
  material: THREE.MeshBasicMaterial
  meshes: THREE.Mesh[]
}

interface BucketRegion extends AdaptiveFillRegion {
  mirroredTris: number[]
}

export type SmartKind = 'crevice' | 'edge'

const BED_SIZE = 256
const MAX_PENDING_PAINT_POINTS = 8
const MAX_SEGMENT_STAMPS = 24
const ADAPTIVE_MAX_DEPTH = 8
const ADAPTIVE_EDGE_PX = 3
const PHYSICS_TIME_SCALE = 1.35
const PHYSICS_GRAVITY_MM_S2 = 820
const PHYSICS_MAX_SUBSTEP_S = 1 / 120
export class Viewer {
  private renderer: THREE.WebGLRenderer
  private scene = new THREE.Scene()
  private camera: THREE.PerspectiveCamera
  private controls: OrbitControls
  private cameraNavigation: CameraNavigation
  private transformControls: TransformControls
  private transformHelper: THREE.Object3D
  private assemblySelectionBox: THREE.BoxHelper
  private modelRoot = new THREE.Group()
  private plateRoots: THREE.Group[] = []
  private activePlate = 0
  private entries: MeshEntry[] = []
  private raycaster = new THREE.Raycaster()
  private hooks: ViewerHooks
  private canvas: HTMLCanvasElement
  private resizeObserver: ResizeObserver
  private brushCursor: HTMLDivElement
  private lassoCanvas: HTMLCanvasElement
  private lassoCtx: CanvasRenderingContext2D | null
  private canvasRect: DOMRect
  private viewportWidth = 0
  private viewportHeight = 0
  private lassoDpr = 0

  private baseDpr = Math.min(window.devicePixelRatio, 2)
  private totalTris = 0

  private symmetryAxis: 'off' | 'x' | 'y' | 'z' = 'off'
  private symPlane: THREE.Mesh<THREE.PlaneGeometry, THREE.MeshBasicMaterial>

  private wireframeOn = false
  private wireMeshes: THREE.Mesh[] = []
  private modelMaterial: THREE.MeshStandardMaterial | null = null
  private instanceMaterials = new Map<number, THREE.MeshStandardMaterial>()
  private instanceMeshes = new Map<number, THREE.Mesh>()
  private assemblyHandles = new Map<number, THREE.Group>()
  private assemblyEnabled = false
  private assemblySnap = true
  private assemblyGuides = true
  private assemblyGuideSnap = true
  private assemblyGhost = false
  private paintFocusInstance: number | null = null
  private paintFocusEnabled = false
  private objectHoverEmptyGeometry = new THREE.BufferGeometry()
  private objectHoverMaterial = new THREE.MeshBasicMaterial({
    color: 0x7767ee,
    side: THREE.BackSide,
    transparent: true,
    opacity: 0.52,
    depthWrite: false,
    toneMapped: false,
  })
  private objectHoverDepthMaterial = new THREE.MeshBasicMaterial({
    colorWrite: false,
    depthWrite: true,
    depthTest: true,
    side: THREE.FrontSide,
  })
  private objectHoverOutline = new THREE.Mesh(this.objectHoverEmptyGeometry, this.objectHoverMaterial)
  private objectHoverDepth = new THREE.Mesh(this.objectHoverEmptyGeometry, this.objectHoverDepthMaterial)
  private objectHoverTarget: THREE.Mesh | null = null
  private pendingObjectHover: { x: number; y: number } | null = null
  private assemblyRegistrationMarks = false
  private assemblyExplosion = 0
  private assemblyPhysics = false
  private assemblyPlaceOnFace = false
  private physicsGrab: PhysicsGrabState | null = null
  private physicsFall: PhysicsFallState | null = null
  private assemblyLocked = new Set<number>()
  private assemblySelected: THREE.Object3D | null = null
  private assemblyTransformMode: 'translate' | 'rotate' = 'translate'
  private assemblyShiftPressed = false
  private layoutView: LayoutView = 'print'
  private assemblyGuideMaterial = new THREE.LineDashedMaterial({
    color: 0x62a8ff,
    transparent: true,
    opacity: 0.38,
    dashSize: 4,
    gapSize: 3,
    depthTest: false,
    depthWrite: false,
  })
  private assemblyGuideLines = new THREE.LineSegments(
    new THREE.BufferGeometry(),
    this.assemblyGuideMaterial
  )
  private assemblyFaceHighlight = new THREE.Group()
  private assemblyFaceFill = new THREE.Mesh(
    new THREE.BufferGeometry(),
    new THREE.MeshBasicMaterial({
      color: 0x248dff,
      transparent: true,
      opacity: 0.22,
      side: THREE.DoubleSide,
      depthWrite: false,
      polygonOffset: true,
      polygonOffsetFactor: -5,
      polygonOffsetUnits: -5,
    })
  )
  private assemblyFaceEdges = new LineSegments2(
    new LineSegmentsGeometry(),
    new LineMaterial({
      color: 0x1685ff,
      linewidth: 3,
      transparent: true,
      opacity: 1,
      depthTest: true,
      depthWrite: false,
    })
  )
  private assemblyFaceHighlightMesh: THREE.Mesh | null = null
  private assemblyFaceHighlightTriangles = new Set<number>()
  private physicsGrabMarker = new THREE.Mesh(
    new THREE.SphereGeometry(1.6, 20, 12),
    new THREE.MeshBasicMaterial({
      color: 0xffc34f,
      transparent: true,
      opacity: 0.9,
      depthTest: false,
      depthWrite: false,
    })
  )
  private wireMaterial = new THREE.MeshBasicMaterial({
    wireframe: true,
    color: 0x10131a,
    transparent: true,
    opacity: 0.55,
    depthWrite: false,
  })
  private adaptiveRenderer: AdaptivePaintRenderer

  private imageOverlays: ImageOverlay[] = []
  private imageTextures = new Map<number, THREE.Texture>()
  private imageTextureUrls = new Map<number, string>()
  private imageCompositeMeshes = new Map<number, THREE.Mesh<THREE.BufferGeometry, THREE.ShaderMaterial>>()
  private imageLoads = new Map<number, string>()
  private transparentImageTexture = (() => {
    const texture = new THREE.DataTexture(new Uint8Array([0, 0, 0, 0]), 1, 1)
    texture.needsUpdate = true
    return texture
  })()
  private imageOcclusion: ProjectedImageOcclusion

  private strokeActive = false
  /** Pointer released; queued stamps still drain before history commit. */
  private strokeEnding = false
  private strokePointerId = -1
  private strokePointerType = ''
  private activeTouches = new Set<number>()
  /** Live positions of touch pointers driving the camera gesture. */
  private touchPoints = new Map<number, { x: number; y: number }>()
  /** Once true, all touches steer the camera until every finger lifts. */
  private cameraGesture = false
  /** Mouse/trackpad camera override active while painting or assembling. */
  private pointerCameraGesture: {
    pointerId: number
    mode: PointerCameraMode
    x: number
    y: number
  } | null = null
  /** Primary-pointer click candidate while Select/Camera lets OrbitControls drag. */
  private objectSelectTap: { pointerId: number; x: number; y: number; t: number } | null = null
  /** Space temporarily turns primary drag into canvas pan. */
  private spacePanPressed = false
  /** Orbit fling velocity, decayed each frame after release. */
  /** Tap bookkeeping for double-tap-to-fit in orbit mode. */
  private tapDown = new Map<number, { x: number; y: number; t: number }>()
  private lastTap: { x: number; y: number; t: number } | null = null
  private colorCache = new Map<string, [number, number, number]>()
  /** Pointer path waiting for the next frame's paint pass. */
  private pendingPaint: PaintSample[] = []
  /** Interpolated stamps waiting for bounded per-frame execution. */
  private paintQueue: PaintSample[] = []
  /** Pressure of the newest event of the running stroke (mouse reports ~0.5). */
  private strokePressure = 0.5
  /** Screen points of the loop being drawn; non-null only while lassoing. */
  private lassoPoints: { x: number; y: number }[] | null = null
  /** Latest hover position (Pencil floating near the screen, or mouse). */
  private pendingHover: { x: number; y: number } | null = null
  private lastHoverPosition: { x: number; y: number } | null = null
  /** Temporary bucket region tint. Never changes paint state. */
  private fillPreview: FillPreview | null = null
  /** Surface-conforming cursor: ring for brush/eraser, ball for sphere tool. */
  private hoverRing: THREE.Mesh<THREE.RingGeometry, THREE.MeshBasicMaterial>
  private hoverSphere: THREE.Mesh<THREE.SphereGeometry, THREE.MeshBasicMaterial>
  private hoverOnSurface = false
  /** Two horizontal planes plus outline show exact world-Z band before painting. */
  private heightGhost = new THREE.Group()
  private heightGhostStart: THREE.Mesh<THREE.PlaneGeometry, THREE.MeshBasicMaterial>
  private heightGhostEnd: THREE.Mesh<THREE.PlaneGeometry, THREE.MeshBasicMaterial>
  private heightGhostBounds = new THREE.Box3()
  private heightGhostBox: THREE.Box3Helper
  private lastHeightPreviewStart: number | null = null
  private lastHeightPreviewEnd: number | null = null
  /** Last pointer position converted into queued stamps. */
  private lastQueuedPaintPt: PaintSample | null = null
  /** First point in a locked stroke; remains fixed until pointer release. */
  private strokeAnchorPt: { x: number; y: number } | null = null
  /** Camera distance of the last raycast hit, for sizing the sphere cursor. */
  private lastHitDistance: number | null = null
  /** Clips world-space geometry above the selected section height. */
  private sectionPlane = new THREE.Plane(new THREE.Vector3(0, 0, -1), 0)
  private sectionEnabled = false
  private sectionRatio = 0.5
  private rayNdc = new THREE.Vector2()
  private rayTargets: THREE.Mesh[] = []
  private lastCameraView: CameraViewFrame | null = null
  private brushNormalMatrix = new THREE.Matrix3()
  private brushWorld = new THREE.Vector3()
  private brushNormal = new THREE.Vector3()
  private brushToTriangle = new THREE.Vector3()
  private brushAccepted: BrushCandidate[] = []
  private brushQueue: number[] = []
  private occlusionWorld = new THREE.Vector3()
  private colorInsideLinesStroke = new ColorInsideLinesStroke()

  constructor(canvas: HTMLCanvasElement, hooks: ViewerHooks) {
    this.canvas = canvas
    this.hooks = hooks
    // desynchronized skips compositor sync where supported (input-to-photon
    // latency), and MSAA is skipped at retina DPR where it costs fill rate
    // but is barely visible.
    const gl = canvas.getContext('webgl2', {
      antialias: this.baseDpr < 2,
      desynchronized: true,
      powerPreference: 'high-performance',
    }) as WebGL2RenderingContext | null
    this.renderer = gl
      ? new THREE.WebGLRenderer({ canvas, context: gl })
      : new THREE.WebGLRenderer({ canvas, antialias: true })
    this.renderer.setPixelRatio(this.baseDpr)
    this.renderer.localClippingEnabled = true
    this.imageOcclusion = new ProjectedImageOcclusion(this.renderer, BED_SIZE)
    this.adaptiveRenderer = new AdaptivePaintRenderer({
      wireMaterial: this.wireMaterial,
      paintState: (meshIndex, triangleIndex) => this.hooks.paintState(meshIndex, triangleIndex),
      colorForState: (state) => this.hooks.colorForState(state),
      setDetailVisibility: (object, visible) => this.setAssemblyDetailVisibility(object, visible),
    })

    this.camera = new THREE.PerspectiveCamera(45, 1, 0.1, 5000)
    this.camera.up.set(0, 0, 1)
    this.camera.position.set(BED_SIZE / 2 + 250, -220, 220)

    this.raycaster.firstHitOnly = true

    this.scene.background = new THREE.Color(getComputedStyle(document.documentElement).getPropertyValue('--canvas').trim() || '#1B1C1F')
    this.scene.add(new THREE.HemisphereLight(0xffffff, 0x8b96a5, 1.25))
    const dir = new THREE.DirectionalLight(0xffffff, 1.6)
    dir.position.set(1, -1.5, 2)
    this.scene.add(dir)

    const grid = new THREE.GridHelper(BED_SIZE, 16, 0x3a3e47, 0x26292f)
    grid.rotation.x = Math.PI / 2
    grid.position.set(BED_SIZE / 2, BED_SIZE / 2, 0)
    this.scene.add(grid)
    this.scene.add(this.modelRoot)
    this.objectHoverDepth.visible = false
    this.objectHoverDepth.matrixAutoUpdate = false
    this.objectHoverDepth.renderOrder = 6
    this.objectHoverDepth.raycast = () => {}
    this.scene.add(this.objectHoverDepth)
    this.objectHoverOutline.visible = false
    this.objectHoverOutline.matrixAutoUpdate = false
    this.objectHoverOutline.renderOrder = 7
    this.objectHoverOutline.raycast = () => {}
    this.scene.add(this.objectHoverOutline)
    this.brushCursor = document.createElement('div')
    this.brushCursor.className = 'brush-cursor'
    ;(canvas.parentElement ?? document.body).appendChild(this.brushCursor)

    this.lassoCanvas = document.createElement('canvas')
    this.lassoCanvas.className = 'lasso-overlay'
    ;(canvas.parentElement ?? document.body).appendChild(this.lassoCanvas)
    this.lassoCtx = this.lassoCanvas.getContext('2d')

    this.hoverRing = new THREE.Mesh(
      new THREE.RingGeometry(0.85, 1, 48),
      new THREE.MeshBasicMaterial({
        color: 0xffffff,
        transparent: true,
        opacity: 0.95,
        side: THREE.DoubleSide,
        depthWrite: false,
        // Curved surfaces swallow a flat ring; draw on top like sculpt cursors.
        depthTest: false,
      })
    )
    this.hoverRing.visible = false
    this.hoverRing.renderOrder = 10
    this.scene.add(this.hoverRing)

    this.assemblyFaceFill.raycast = () => {}
    this.assemblyFaceFill.renderOrder = 18
    this.assemblyFaceEdges.raycast = () => {}
    this.assemblyFaceEdges.renderOrder = 19
    this.assemblyFaceHighlight.add(this.assemblyFaceFill, this.assemblyFaceEdges)
    this.assemblyFaceHighlight.visible = false

    this.hoverSphere = new THREE.Mesh(
      new THREE.SphereGeometry(1, 32, 20),
      new THREE.MeshBasicMaterial({ color: 0xffffff, transparent: true, opacity: 0.25, depthWrite: false })
    )
    this.hoverSphere.visible = false
    this.hoverSphere.renderOrder = 10
    this.scene.add(this.hoverSphere)

    this.heightGhostStart = new THREE.Mesh(
      new THREE.PlaneGeometry(1, 1),
      new THREE.MeshBasicMaterial({
        color: 0x5b7cfa,
        transparent: true,
        opacity: 0.2,
        side: THREE.DoubleSide,
        depthWrite: false,
        depthTest: false,
      })
    )
    this.heightGhostEnd = new THREE.Mesh(
      new THREE.PlaneGeometry(1, 1),
      new THREE.MeshBasicMaterial({
        color: 0xff765f,
        transparent: true,
        opacity: 0.2,
        side: THREE.DoubleSide,
        depthWrite: false,
        depthTest: false,
      })
    )
    this.heightGhostBox = new THREE.Box3Helper(this.heightGhostBounds, 0x8a76e8)
    const heightGhostBoxMaterial = this.heightGhostBox.material as THREE.LineBasicMaterial
    heightGhostBoxMaterial.transparent = true
    heightGhostBoxMaterial.opacity = 0.72
    heightGhostBoxMaterial.depthTest = false
    heightGhostBoxMaterial.depthWrite = false
    this.heightGhostStart.raycast = () => {}
    this.heightGhostEnd.raycast = () => {}
    this.heightGhostBox.raycast = () => {}
    this.heightGhostStart.renderOrder = 8
    this.heightGhostEnd.renderOrder = 8
    this.heightGhostBox.renderOrder = 9
    this.heightGhost.add(this.heightGhostStart, this.heightGhostEnd, this.heightGhostBox)
    this.heightGhost.visible = false
    this.scene.add(this.heightGhost)

    this.symPlane = new THREE.Mesh(
      new THREE.PlaneGeometry(1, 1),
      new THREE.MeshBasicMaterial({
        color: 0x2c66d4,
        transparent: true,
        opacity: 0.1,
        side: THREE.DoubleSide,
        depthWrite: false,
      })
    )
    this.symPlane.visible = false
    this.scene.add(this.symPlane)

    // TransformControls owns gizmo pointer events before paint/orbit handlers.
    this.transformControls = new TransformControls(this.camera, canvas)
    this.transformControls.enabled = false
    this.transformControls.setSpace('world')
    this.transformControls.setSize(0.45)
    this.transformHelper = this.transformControls.getHelper()
    this.transformHelper.visible = false
    this.scene.add(this.transformHelper)
    this.assemblySelectionBox = new THREE.BoxHelper(new THREE.Object3D(), 0x62a8ff)
    this.assemblySelectionBox.visible = false
    this.assemblySelectionBox.raycast = () => {}
    this.scene.add(this.assemblySelectionBox)
    this.assemblyGuideLines.visible = false
    this.assemblyGuideLines.frustumCulled = false
    this.assemblyGuideLines.renderOrder = 8
    this.assemblyGuideLines.raycast = () => {}
    this.scene.add(this.assemblyGuideLines)
    this.physicsGrabMarker.visible = false
    this.physicsGrabMarker.renderOrder = 20
    this.physicsGrabMarker.raycast = () => {}
    this.scene.add(this.physicsGrabMarker)

    this.transformControls.addEventListener('dragging-changed', (event) => {
      const dragging = Boolean(event.value)
      this.controls.enabled = !dragging
    })
    this.transformControls.addEventListener('objectChange', () => {
      this.rememberAssemblyTransform(this.assemblySelected)
      this.updateAssemblySelectionVisual()
      this.notifyAssemblyTransform()
    })
    this.transformControls.addEventListener('mouseDown', () => {
      this.hooks.onAssemblyEditStart()
    })
    this.transformControls.addEventListener('mouseUp', () => {
      if (this.assemblyGuideSnap) this.snapAssemblyToFaceLines(AUTO_FACE_LINE_SNAP_DISTANCE_MM)
      if (this.assemblySnap) this.snapAssemblySelection(AUTO_CONTACT_SNAP_DISTANCE_MM)
      this.updateAssemblySelectionVisual()
      this.notifyAssemblyTransform()
      this.hooks.onAssemblyEditEnd()
    })
    window.addEventListener('keydown', this.onModifierKey)
    window.addEventListener('keyup', this.onModifierKey)
    window.addEventListener('blur', this.onAssemblyWindowBlur)

    this.canvasRect = canvas.getBoundingClientRect()

    // Paint listeners must be registered BEFORE OrbitControls attaches its
    // own, so stopImmediatePropagation() can withhold painted gestures.
    canvas.addEventListener('pointerdown', this.onPointerDown)
    canvas.addEventListener('pointermove', this.onPointerMove)
    canvas.addEventListener('pointerup', this.onPointerUp)
    canvas.addEventListener('pointercancel', this.onPointerUp)
    canvas.addEventListener('pointerleave', this.onPointerLeave)
    canvas.addEventListener('contextmenu', this.onContextMenu)

    this.controls = new OrbitControls(this.camera, canvas)
    this.controls.enableDamping = true
    this.controls.dampingFactor = 0.12
    this.controls.target.set(BED_SIZE / 2, BED_SIZE / 2, 20)
    this.controls.touches = { ONE: THREE.TOUCH.ROTATE, TWO: THREE.TOUCH.DOLLY_PAN }
    this.cameraNavigation = new CameraNavigation(this.camera, this.controls)
    // Heavy models: render at reduced resolution while orbiting so camera
    // moves stay at full frame rate; snaps back to sharp on release.
    this.controls.addEventListener('start', () => {
      this.setOrbitActive(true)
      this.hideObjectHover()
    })
    this.controls.addEventListener('end', () => this.setOrbitActive(false))

    this.resizeObserver = new ResizeObserver(() => this.resize())
    this.resizeObserver.observe(canvas.parentElement ?? canvas)
    this.resize()

    this.renderer.setAnimationLoop(() => {
      this.flushPaint()
      this.adaptiveRenderer.flush()
      this.drawLasso()
      this.processObjectHover()
      this.processHover()
      this.updateAssemblySelectionVisual()
      this.updatePhysicsGrab()
      this.updatePhysicsFall()
      this.cameraNavigation.stepMomentum(this.cameraGesture || this.strokeActive)
      this.controls.update()
      this.emitCameraView()
      this.updateImageScreenFrames()
      this.imageOcclusion.flush()
      this.renderer.render(this.scene, this.camera)
    })
  }

  dispose(): void {
    this.renderer.setAnimationLoop(null)
    this.resizeObserver.disconnect()
    this.canvas.removeEventListener('pointerdown', this.onPointerDown)
    this.canvas.removeEventListener('pointermove', this.onPointerMove)
    this.canvas.removeEventListener('pointerup', this.onPointerUp)
    this.canvas.removeEventListener('pointercancel', this.onPointerUp)
    this.canvas.removeEventListener('pointerleave', this.onPointerLeave)
    this.canvas.removeEventListener('contextmenu', this.onContextMenu)
    window.removeEventListener('keydown', this.onModifierKey)
    window.removeEventListener('keyup', this.onModifierKey)
    window.removeEventListener('blur', this.onAssemblyWindowBlur)
    this.canvas.classList.remove('space-pan-ready', 'space-pan-active')
    this.clearDocument()
    for (const texture of this.imageTextures.values()) texture.dispose()
    this.imageTextures.clear()
    this.imageTextureUrls.clear()
    this.imageLoads.clear()
    this.transparentImageTexture.dispose()
    this.controls.dispose()
    this.transformControls.dispose()
    this.wireMaterial.dispose()
    this.adaptiveRenderer.dispose()
    this.hoverRing.geometry.dispose()
    this.hoverRing.material.dispose()
    this.hoverSphere.geometry.dispose()
    this.hoverSphere.material.dispose()
    this.assemblyFaceFill.geometry.dispose()
    this.assemblyFaceFill.material.dispose()
    this.assemblyFaceEdges.geometry.dispose()
    this.assemblyFaceEdges.material.dispose()
    this.objectHoverEmptyGeometry.dispose()
    this.objectHoverMaterial.dispose()
    this.objectHoverDepthMaterial.dispose()
    this.heightGhostStart.geometry.dispose()
    this.heightGhostStart.material.dispose()
    this.heightGhostEnd.geometry.dispose()
    this.heightGhostEnd.material.dispose()
    this.heightGhostBox.geometry.dispose()
    ;(this.heightGhostBox.material as THREE.Material).dispose()
    this.symPlane.geometry.dispose()
    this.symPlane.material.dispose()
    this.imageOcclusion.dispose()
    this.assemblyGuideLines.geometry.dispose()
    this.assemblyGuideMaterial.dispose()
    this.physicsGrabMarker.geometry.dispose()
    ;(this.physicsGrabMarker.material as THREE.Material).dispose()
    this.renderer.dispose()
    this.brushCursor.remove()
    this.lassoCanvas.remove()
  }

  private hideBrushCursor = (): void => {
    this.brushCursor.style.display = 'none'
  }

  private onContextMenu = (e: MouseEvent): void => {
    e.preventDefault()
  }

  private onPointerLeave = (): void => {
    this.objectSelectTap = null
    this.hideObjectHover()
    this.pendingHover = null
    this.lastHoverPosition = null
    this.hideBrushCursor()
    this.hideHoverIndicator()
  }

  private setOrbitActive(active: boolean): void {
    if (this.totalTris < 80_000 || this.baseDpr <= 1) return
    const target = active ? Math.max(this.baseDpr * 0.7, 1) : this.baseDpr
    if (this.renderer.getPixelRatio() !== target) {
      this.renderer.setPixelRatio(target)
      // setPixelRatio already resizes the drawing buffer. Resizing again
      // cleared it twice and caused a visible flash at orbit start/end.
      this.renderer.render(this.scene, this.camera)
    }
  }

  /** Cursor ring radius in px for the current tool. */
  private cursorRadiusPx(settings: ViewerSettings): number {
    if (settings.tool !== 'sphere') return settings.brushRadiusPx
    const dist = this.lastHitDistance ?? this.camera.position.distanceTo(this.controls.target)
    const worldPerPx =
      (2 * dist * Math.tan((this.camera.fov * Math.PI) / 360)) / Math.max(this.canvasRect.height, 1)
    return settings.sphereRadiusMm / Math.max(worldPerPx, 1e-6)
  }

  /** Screen-space ring showing where and how wide the brush will paint. */
  private updateBrushCursor(e: PointerEvent): void {
    const settings = this.hooks.settings()
    const relevant =
      this.entries.length > 0 &&
      settings.tool !== 'fill' &&
      settings.tool !== 'region' &&
      settings.tool !== 'gap' &&
      settings.tool !== 'triangle' &&
      settings.tool !== 'height' &&
      settings.tool !== 'lasso' &&
      settings.tool !== 'picker' &&
      !this.pointerCameraGesture &&
      !this.spacePanPressed &&
      !this.hoverOnSurface && // the 3D surface cursor replaces the flat ring
      settings.mode === 'paint' &&
      (e.pointerType === 'pen' ||
        (e.pointerType === 'mouse' && settings.mode === 'paint' && !e.altKey && !e.metaKey && !e.ctrlKey))
    if (!relevant) {
      this.hideBrushCursor()
      return
    }
    const rect = this.canvasRect
    const d = this.cursorRadiusPx(settings) * 2
    // Predicted events (Apple Pencil) put the ring where the pointer is
    // heading, so the cursor feels glued to the pen tip.
    let px = e.clientX
    let py = e.clientY
    const predicted = e.getPredictedEvents?.()
    if (predicted && predicted.length > 0) {
      px = predicted[predicted.length - 1].clientX
      py = predicted[predicted.length - 1].clientY
    }
    const style = this.brushCursor.style
    style.display = 'block'
    style.width = `${d}px`
    style.height = `${d}px`
    style.left = `${px - rect.left}px`
    style.top = `${py - rect.top}px`
  }

  resize(): void {
    const parent = this.canvas.parentElement
    if (!parent) return
    const w = parent.clientWidth
    const h = parent.clientHeight
    if (w === 0 || h === 0) return
    const sizeChanged = w !== this.viewportWidth || h !== this.viewportHeight
    if (sizeChanged) {
      const previousWidth = this.viewportWidth
      const previousAspect = this.camera.aspect
      this.viewportWidth = w
      this.viewportHeight = h
      this.renderer.setSize(w, h, false)
      this.camera.aspect = w / h
      this.camera.updateProjectionMatrix()
      if (previousWidth > 0 && this.entries.length > 0) {
        this.cameraNavigation.preserveFramingForAspect(previousAspect, this.camera.aspect)
        this.addFramingMargin(this.framingMargin(w) / this.framingMargin(previousWidth))
      }
    }
    this.canvasRect = this.canvas.getBoundingClientRect()

    // The overlay is a separate 2D canvas, so it needs its own backing-store
    // sizing; resetting width also wipes the context transform.
    const dpr = Math.min(window.devicePixelRatio, 2)
    if (sizeChanged || dpr !== this.lassoDpr) {
      this.lassoDpr = dpr
      this.lassoCanvas.width = Math.round(w * dpr)
      this.lassoCanvas.height = Math.round(h * dpr)
      this.lassoCanvas.style.width = `${w}px`
      this.lassoCanvas.style.height = `${h}px`
      this.lassoCtx?.setTransform(dpr, 0, 0, dpr, 0, 0)
    }
  }

  clearDocument(): void {
    this.colorInsideLinesStroke.clear()
    this.finishPhysicsGrab(false)
    this.finishPhysicsFall(false)
    this.clearFillPreview()
    this.hideObjectHover()
    this.objectHoverOutline.geometry = this.objectHoverEmptyGeometry
    this.objectHoverDepth.geometry = this.objectHoverEmptyGeometry
    this.hideAssemblyFaceHighlight()
    this.selectAssemblyMesh(null)
    for (const mesh of this.imageCompositeMeshes.values()) mesh.material.dispose()
    this.modelRoot.clear()
    for (const entry of this.entries) {
      entry.geometry.disposeBoundsTree()
      entry.geometry.dispose()
    }
    this.adaptiveRenderer.clear()
    this.entries = []
    this.plateRoots = []
    this.activePlate = 0
    this.layoutView = 'print'
    this.totalTris = 0
    this.wireMeshes = []
    this.imageCompositeMeshes.clear()
    this.imageOcclusion.clear()
    for (const material of this.instanceMaterials.values()) material.dispose()
    this.instanceMaterials.clear()
    this.instanceMeshes.clear()
    this.assemblyHandles.clear()
    this.assemblyGuideLines.visible = false
    this.assemblyGuideLines.geometry.setAttribute('position', new THREE.Float32BufferAttribute([], 3))
    this.physicsGrabMarker.visible = false
    this.modelMaterial?.dispose()
    this.modelMaterial = null
    this.hideHoverIndicator()
  }

  setWireframe(on: boolean): void {
    this.wireframeOn = on
    for (const wire of this.wireMeshes) this.setAssemblyDetailVisibility(wire, on)
    this.adaptiveRenderer.setWireframe(on)
  }

  setSectionView(enabled: boolean, ratio: number): void {
    this.sectionEnabled = enabled
    this.sectionRatio = Math.min(Math.max(ratio, 0.02), 1)
    this.updateSectionClipping()
    this.hideHoverIndicator()
  }

  private updateSectionClipping(): void {
    const root = this.activePlateRoot()
    if (this.sectionEnabled && root) {
      const box = new THREE.Box3().setFromObject(root)
      if (!box.isEmpty()) {
        this.sectionPlane.constant = box.min.z + (box.max.z - box.min.z) * this.sectionRatio
      }
    }
    const planes = this.sectionEnabled ? [this.sectionPlane] : []
    if (this.modelMaterial) {
      this.modelMaterial.clippingPlanes = planes
      this.modelMaterial.needsUpdate = true
    }
    for (const material of this.instanceMaterials.values()) {
      material.clippingPlanes = planes
      material.needsUpdate = true
    }
    this.wireMaterial.clippingPlanes = planes
    this.wireMaterial.needsUpdate = true
    this.objectHoverMaterial.clippingPlanes = planes
    this.objectHoverMaterial.needsUpdate = true
    this.objectHoverDepthMaterial.clippingPlanes = planes
    this.objectHoverDepthMaterial.needsUpdate = true
    this.adaptiveRenderer.setClippingPlanes(planes)
    for (const mesh of this.imageCompositeMeshes.values()) {
      const material = mesh.material
      material.clippingPlanes = planes
      material.needsUpdate = true
    }
    this.imageOcclusion.setClippingPlanes(planes)
  }

  setImageOverlays(
    overlays: readonly ImageOverlay[],
    layerSets: readonly ImageLayerSet[] = []
  ): void {
    this.imageOverlays = applyImageSetVisibility(overlays, layerSets)
    const ids = new Set(overlays.map((overlay) => overlay.id))

    for (const id of this.imageTextures.keys()) {
      if (ids.has(id)) continue
      this.removeImageResources(id)
    }

    this.imageOverlays.forEach((overlay) => {
      const loadedUrl = this.imageTextureUrls.get(overlay.id)
      if (loadedUrl && loadedUrl !== overlay.url) this.removeImageResources(overlay.id)

      const texture = this.imageTextures.get(overlay.id)
      if (texture) return
      if (this.imageLoads.get(overlay.id) === overlay.url) return
      this.loadImageLayer(overlay)
    })
    this.updateImageCompositeMaterials()
  }

  private imageProjectorBounds(): { center: THREE.Vector3; box: THREE.Box3 } {
    const root = this.activePlateRoot()
    if (!root) {
      const center = this.controls.target.clone()
      return { center, box: new THREE.Box3().setFromCenterAndSize(center, new THREE.Vector3(BED_SIZE, BED_SIZE, BED_SIZE)) }
    }
    root.updateMatrixWorld(true)
    const box = new THREE.Box3().setFromObject(root)
    if (box.isEmpty()) {
      const center = this.controls.target.clone()
      return { center, box: new THREE.Box3().setFromCenterAndSize(center, new THREE.Vector3(BED_SIZE, BED_SIZE, BED_SIZE)) }
    }
    return { center: box.getCenter(new THREE.Vector3()), box }
  }

  /** Fixed world projector created from current view; shared by every object. */
  createImageProjector(aspectRatio = 1): ImageProjectorFrame {
    this.camera.updateMatrixWorld(true)
    const { center, box } = this.imageProjectorBounds()
    const right = new THREE.Vector3().setFromMatrixColumn(this.camera.matrixWorld, 0).normalize()
    const up = new THREE.Vector3().setFromMatrixColumn(this.camera.matrixWorld, 1).normalize()
    const direction = this.camera.getWorldDirection(new THREE.Vector3()).normalize()
    const corners: THREE.Vector3[] = []
    for (const x of [box.min.x, box.max.x]) {
      for (const y of [box.min.y, box.max.y]) {
        for (const z of [box.min.z, box.max.z]) corners.push(new THREE.Vector3(x, y, z))
      }
    }
    let minRight = Infinity
    let maxRight = -Infinity
    let minUp = Infinity
    let maxUp = -Infinity
    for (const corner of corners) {
      const relative = corner.sub(center)
      const horizontal = relative.dot(right)
      const vertical = relative.dot(up)
      minRight = Math.min(minRight, horizontal)
      maxRight = Math.max(maxRight, horizontal)
      minUp = Math.min(minUp, vertical)
      maxUp = Math.max(maxUp, vertical)
    }
    const aspect = Math.min(Math.max(Number.isFinite(aspectRatio) ? aspectRatio : 1, 0.2), 5)
    const size = Math.max(maxRight - minRight, (maxUp - minUp) * aspect, 1e-3) * 1.05
    return {
      center: { x: center.x, y: center.y, z: center.z },
      right: { x: right.x, y: right.y, z: right.z },
      up: { x: up.x, y: up.y, z: up.z },
      direction: { x: direction.x, y: direction.y, z: direction.z },
      size,
    }
  }

  private makeImageCompositeMaterial(): THREE.ShaderMaterial {
    const uniforms: Record<string, THREE.IUniform> = {
      assemblyMatrix: { value: new THREE.Matrix4() },
    }
    const declarations: string[] = []
    const composites: string[] = []
    for (let i = 0; i < MAX_COMPOSITED_IMAGE_LAYERS; i++) {
      uniforms[`imageMap${i}`] = { value: this.transparentImageTexture }
      uniforms[`layerEnabled${i}`] = { value: 0 }
      uniforms[`layerOpacity${i}`] = { value: 0 }
      uniforms[`projectorCenter${i}`] = { value: new THREE.Vector3() }
      uniforms[`projectorRight${i}`] = { value: new THREE.Vector3(1, 0, 0) }
      uniforms[`projectorUp${i}`] = { value: new THREE.Vector3(0, 0, 1) }
      uniforms[`projectorDirection${i}`] = { value: new THREE.Vector3(0, 1, 0) }
      uniforms[`projectorSize${i}`] = { value: new THREE.Vector2(BED_SIZE, BED_SIZE) }
      uniforms[`projectorDepthMap${i}`] = { value: this.transparentImageTexture }
      uniforms[`projectorDepthMatrix${i}`] = { value: new THREE.Matrix4() }
      uniforms[`projectorDepthEnabled${i}`] = { value: 0 }
      uniforms[`repeatImage${i}`] = { value: 0 }
      uniforms[`mirrorImage${i}`] = { value: 0 }
      uniforms[`surfaceMode${i}`] = { value: 0 }
      uniforms[`distortionMode${i}`] = { value: 0 }
      for (let anchor = 0; anchor < 4; anchor++) {
        uniforms[`surfaceAnchor${i}_${anchor}`] = { value: new THREE.Vector3() }
      }
      declarations.push(`
        uniform sampler2D imageMap${i};
        uniform float layerEnabled${i};
        uniform float layerOpacity${i};
        uniform vec3 projectorCenter${i};
        uniform vec3 projectorRight${i};
        uniform vec3 projectorUp${i};
        uniform vec3 projectorDirection${i};
        uniform vec2 projectorSize${i};
        uniform sampler2D projectorDepthMap${i};
        uniform mat4 projectorDepthMatrix${i};
        uniform float projectorDepthEnabled${i};
        uniform float repeatImage${i};
        uniform float mirrorImage${i};
        uniform float surfaceMode${i};
        uniform float distortionMode${i};
        uniform vec3 surfaceAnchor${i}_0;
        uniform vec3 surfaceAnchor${i}_1;
        uniform vec3 surfaceAnchor${i}_2;
        uniform vec3 surfaceAnchor${i}_3;
      `)
      composites.push(`
        if (layerEnabled${i} > 0.5) {
          vec3 delta${i} = vProjectorPosition - projectorCenter${i};
          vec2 uv${i} = vec2(
            dot(delta${i}, projectorRight${i}) / projectorSize${i}.x,
            dot(delta${i}, projectorUp${i}) / projectorSize${i}.y
          ) + 0.5;
          bool usable${i} = true;
          float facing${i} = dot(normalize(vProjectorNormal), -normalize(projectorDirection${i}));
          float distortion${i} = 0.0;
          if (surfaceMode${i} > 0.5) {
            vec3 surfaceCenter${i} = (surfaceAnchor${i}_0 + surfaceAnchor${i}_1 + surfaceAnchor${i}_2 + surfaceAnchor${i}_3) * 0.25;
            vec3 edgeMid${i}_0 = (surfaceAnchor${i}_0 + surfaceAnchor${i}_1) * 0.5;
            vec3 edgeMid${i}_1 = (surfaceAnchor${i}_1 + surfaceAnchor${i}_2) * 0.5;
            vec3 edgeMid${i}_2 = (surfaceAnchor${i}_2 + surfaceAnchor${i}_3) * 0.5;
            vec3 edgeMid${i}_3 = (surfaceAnchor${i}_3 + surfaceAnchor${i}_0) * 0.5;
            float boundaryTolerance${i} = max(projectorSize${i}.x, projectorSize${i}.y) * 0.0001;
            if (repeatImage${i} < 0.5 && (
              dot(vProjectorPosition - edgeMid${i}_0, normalize(surfaceCenter${i} - edgeMid${i}_0)) < -boundaryTolerance${i} ||
              dot(vProjectorPosition - edgeMid${i}_1, normalize(surfaceCenter${i} - edgeMid${i}_1)) < -boundaryTolerance${i} ||
              dot(vProjectorPosition - edgeMid${i}_2, normalize(surfaceCenter${i} - edgeMid${i}_2)) < -boundaryTolerance${i} ||
              dot(vProjectorPosition - edgeMid${i}_3, normalize(surfaceCenter${i} - edgeMid${i}_3)) < -boundaryTolerance${i}
            )) usable${i} = false;
            float left${i} = imageSegmentDistance(vProjectorPosition, surfaceAnchor${i}_0, surfaceAnchor${i}_3);
            float right${i} = imageSegmentDistance(vProjectorPosition, surfaceAnchor${i}_1, surfaceAnchor${i}_2);
            float top${i} = imageSegmentDistance(vProjectorPosition, surfaceAnchor${i}_0, surfaceAnchor${i}_1);
            float bottom${i} = imageSegmentDistance(vProjectorPosition, surfaceAnchor${i}_3, surfaceAnchor${i}_2);
            uv${i} = vec2(
              left${i} / max(left${i} + right${i}, 0.00001),
              bottom${i} / max(top${i} + bottom${i}, 0.00001)
            );
            distortion${i} = abs((left${i} + right${i}) - (top${i} + bottom${i})) /
              max(max(left${i} + right${i}, top${i} + bottom${i}), 0.00001);
          } else if (facing${i} <= 0.0) {
            if (mirrorImage${i} < 0.5) usable${i} = false;
            else uv${i}.x = 1.0 - uv${i}.x;
          }
          if (repeatImage${i} < 0.5 &&
              (uv${i}.x < 0.0 || uv${i}.x > 1.0 || uv${i}.y < 0.0 || uv${i}.y > 1.0)) {
            usable${i} = false;
          }
          if (usable${i} && projectorDepthEnabled${i} > 0.5) {
            vec4 depthClip${i} = projectorDepthMatrix${i} * vec4(vProjectorPosition, 1.0);
            vec3 depthSample${i} = depthClip${i}.xyz / depthClip${i}.w * 0.5 + 0.5;
            bool depthInside${i} =
              depthSample${i}.x >= 0.0 && depthSample${i}.x <= 1.0 &&
              depthSample${i}.y >= 0.0 && depthSample${i}.y <= 1.0 &&
              depthSample${i}.z >= 0.0 && depthSample${i}.z <= 1.0;
            if (depthInside${i}) {
              float firstDepth${i} = texture2D(projectorDepthMap${i}, depthSample${i}.xy).x;
              if (depthSample${i}.z > firstDepth${i} + 0.0015) usable${i} = false;
            }
          }
          if (usable${i}) {
            vec4 texel${i} = texture2D(imageMap${i}, uv${i});
            if (distortionMode${i} > 0.5) {
              texel${i}.rgb = mix(vec3(0.12, 0.75, 0.35), vec3(1.0, 0.18, 0.08), clamp(distortion${i} * 2.0, 0.0, 1.0));
              texel${i}.a = max(texel${i}.a, 0.65);
            }
            float alpha${i} = texel${i}.a * layerOpacity${i};
            vec4 source${i} = vec4(texel${i}.rgb * alpha${i}, alpha${i});
            composite = source${i} + composite * (1.0 - alpha${i});
          }
        }
      `)
    }
    return new THREE.ShaderMaterial({
      uniforms,
      vertexShader: `
        #include <clipping_planes_pars_vertex>
        varying vec3 vProjectorPosition;
        varying vec3 vProjectorNormal;
        uniform mat4 assemblyMatrix;
        void main() {
          vec4 worldPosition = modelMatrix * vec4(position, 1.0);
          vec4 assemblyPosition = assemblyMatrix * vec4(position, 1.0);
          vProjectorPosition = assemblyPosition.xyz;
          vProjectorNormal = normalize(mat3(assemblyMatrix) * normal);
          vec4 mvPosition = viewMatrix * worldPosition;
          gl_Position = projectionMatrix * mvPosition;
          #include <clipping_planes_vertex>
        }
      `,
      fragmentShader: `
        ${declarations.join('\n')}
        varying vec3 vProjectorPosition;
        varying vec3 vProjectorNormal;
        float imageSegmentDistance(vec3 point, vec3 a, vec3 b) {
          vec3 ab = b - a;
          float length2 = dot(ab, ab);
          float t = length2 > 0.0000001 ? clamp(dot(point - a, ab) / length2, 0.0, 1.0) : 0.0;
          return length(point - (a + ab * t));
        }
        #include <clipping_planes_pars_fragment>
        void main() {
          #include <clipping_planes_fragment>
          vec4 composite = vec4(0.0);
          ${composites.join('\n')}
          if (composite.a < 0.01) discard;
          gl_FragColor = vec4(composite.rgb / composite.a, composite.a);
          #include <tonemapping_fragment>
          #include <colorspace_fragment>
        }
      `,
      transparent: true,
      depthWrite: false,
      polygonOffset: true,
      // Above base surface (+1) and adaptive paint overlay (-2).
      polygonOffsetFactor: -4,
      polygonOffsetUnits: -4,
      clipping: true,
      clippingPlanes: this.sectionEnabled ? [this.sectionPlane] : [],
    })
  }

  private loadImageLayer(overlay: ImageOverlay): void {
    const { id, url } = overlay
    this.imageLoads.set(id, url)
    new THREE.TextureLoader().load(
      url,
      (texture) => {
        this.imageLoads.delete(id)
        const index = this.imageOverlays.findIndex((layer) => layer.id === id && layer.url === url)
        if (index < 0) {
          texture.dispose()
          return
        }
        texture.colorSpace = THREE.SRGBColorSpace
        texture.wrapS = THREE.RepeatWrapping
        texture.wrapT = THREE.RepeatWrapping
        texture.center.set(0.5, 0.5)
        this.imageTextures.set(id, texture)
        this.imageTextureUrls.set(id, url)
        this.updateImageCompositeMaterials()
      },
      undefined,
      () => this.imageLoads.delete(id)
    )
  }

  private assemblyWorldMatrix(instanceIndex: number, target = new THREE.Matrix4()): THREE.Matrix4 | null {
    const handle = this.assemblyHandles.get(instanceIndex)
    const base = this.instanceMeshes.get(instanceIndex)
    const assemblyMatrix = handle?.userData.assemblyMatrix as THREE.Matrix4 | undefined
    if (!handle || !base || !assemblyMatrix) return null
    handle.parent?.updateMatrixWorld(true)
    base.updateMatrix()
    return target
      .copy(handle.parent?.matrixWorld ?? new THREE.Matrix4())
      .multiply(assemblyMatrix)
      .multiply(base.matrix)
  }

  private rebuildImageOcclusionMeshes(): void {
    const blockers = []
    for (const [instanceIndex, base] of this.instanceMeshes) {
      const matrix = this.assemblyWorldMatrix(instanceIndex)
      const handle = this.assemblyHandles.get(instanceIndex)
      if (!matrix || !handle) continue
      blockers.push({
        instanceIndex,
        geometry: base.geometry,
        matrix,
        visible: this.instanceIsVisible(handle),
      })
    }
    this.imageOcclusion.setBlockers(blockers)
  }

  private updateImageOcclusionScene(instanceIndex?: number): void {
    const updates = []
    for (const [index] of this.instanceMeshes) {
      if (instanceIndex !== undefined && index !== instanceIndex) continue
      const world = this.assemblyWorldMatrix(index)
      const handle = this.assemblyHandles.get(index)
      if (!world || !handle) continue
      updates.push({ instanceIndex: index, matrix: world, visible: this.instanceIsVisible(handle) })
    }
    this.imageOcclusion.syncBlockers(updates)
  }

  private updateImageCompositeMaterials(): void {
    const finite = (value: number, fallback: number) => Number.isFinite(value) ? value : fallback
    const layers = this.imageOverlays.slice(-MAX_COMPOSITED_IMAGE_LAYERS)
    const projectors = layers.map((overlay) => overlay
      ? effectiveImageProjector(
          overlay.projector ?? this.createImageProjector(overlay.aspectRatio),
          overlay
        )
      : null
    )
    const bindings = projectors.map((projector, index) => {
      const overlay = layers[index]
      const texture = overlay ? this.imageTextures.get(overlay.id) : undefined
      return projector && overlay?.visible && texture
        ? this.imageOcclusion.bind(projector)
        : null
    })
    const activeKeys = new Set(bindings.flatMap((binding) => binding ? [binding.key] : []))
    for (const mesh of this.imageCompositeMeshes.values()) {
      const material = mesh.material
      let hasVisible = false
      for (let i = 0; i < MAX_COMPOSITED_IMAGE_LAYERS; i++) {
        const overlay = layers[i]
        const texture = overlay ? this.imageTextures.get(overlay.id) : undefined
        material.uniforms[`imageMap${i}`].value = texture ?? this.transparentImageTexture
        material.uniforms[`layerEnabled${i}`].value = overlay?.visible && texture ? 1 : 0
        const binding = bindings[i]
        material.uniforms[`projectorDepthMap${i}`].value =
          binding?.depthTexture ?? this.transparentImageTexture
        material.uniforms[`projectorDepthEnabled${i}`].value = binding ? 1 : 0
        if (binding) material.uniforms[`projectorDepthMatrix${i}`].value = binding.matrix
        if (!overlay || !texture) continue
        const projector = projectors[i]!
        material.uniforms[`layerOpacity${i}`].value = Math.min(Math.max(finite(overlay.opacity, 0.7), 0), 1)
        material.uniforms[`projectorCenter${i}`].value.set(projector.center.x, projector.center.y, projector.center.z)
        material.uniforms[`projectorRight${i}`].value.set(projector.right.x, projector.right.y, projector.right.z)
        material.uniforms[`projectorUp${i}`].value.set(projector.up.x, projector.up.y, projector.up.z)
        material.uniforms[`projectorDirection${i}`].value.set(
          projector.direction.x,
          projector.direction.y,
          projector.direction.z
        )
        material.uniforms[`projectorSize${i}`].value.set(projector.width, projector.height)
        material.uniforms[`repeatImage${i}`].value = overlay.repeat ? 1 : 0
        material.uniforms[`mirrorImage${i}`].value = overlay.mirror ? 1 : 0
        const surface = overlay.mapping === 'surface' && overlay.surfaceAnchors?.length === 4
        material.uniforms[`surfaceMode${i}`].value = surface ? 1 : 0
        material.uniforms[`distortionMode${i}`].value = surface && overlay.showDistortion ? 1 : 0
        if (surface) {
          overlay.surfaceAnchors!.forEach((anchor, anchorIndex) => {
            material.uniforms[`surfaceAnchor${i}_${anchorIndex}`].value.set(anchor.x, anchor.y, anchor.z)
          })
        }
        hasVisible ||= overlay.visible
        const wrap = overlay.repeat && overlay.mirror
          ? THREE.MirroredRepeatWrapping
          : THREE.RepeatWrapping
        if (texture.wrapS !== wrap || texture.wrapT !== wrap) {
          texture.wrapS = wrap
          texture.wrapT = wrap
          texture.needsUpdate = true
        }
      }
      this.setAssemblyDetailVisibility(mesh, hasVisible)
    }
    this.imageOcclusion.prune(activeKeys)
  }

  private updateImageAttachmentMatrix(mesh: THREE.Mesh): void {
    const instanceIndex = (mesh.userData as { instanceIndex?: number }).instanceIndex
    if (instanceIndex === undefined) return
    const world = this.assemblyWorldMatrix(instanceIndex)
    if (!world) return
    const material = mesh.material as THREE.ShaderMaterial
    material.uniforms.assemblyMatrix.value.copy(world)
  }

  private updateImageAttachmentMatrices(instanceIndex?: number): void {
    for (const [index, mesh] of this.imageCompositeMeshes) {
      if (instanceIndex !== undefined && index !== instanceIndex) continue
      this.updateImageAttachmentMatrix(mesh)
    }
    this.updateImageOcclusionScene(instanceIndex)
  }

  private updateImageScreenFrames(): void {
    if (this.layoutView !== 'assembly') {
      this.hooks.onImageScreenFrames({})
      return
    }
    const frames: Record<number, ImageScreenFrame> = {}
    for (const overlay of this.imageOverlays) {
      if (!overlay.visible) continue
      const projector = effectiveImageProjector(
        overlay.projector ?? this.createImageProjector(overlay.aspectRatio),
        overlay
      )
      const worldCorners = overlay.mapping === 'surface' && overlay.surfaceAnchors?.length === 4
        ? overlay.surfaceAnchors
        : projectorCorners(projector)
      const corners = worldCorners.map((corner) => {
        const ndc = new THREE.Vector3(corner.x, corner.y, corner.z).project(this.camera)
        return {
          x: (ndc.x * 0.5 + 0.5) * this.canvasRect.width,
          y: (-ndc.y * 0.5 + 0.5) * this.canvasRect.height,
        }
      }) as ImageScreenFrame['corners']
      frames[overlay.id] = {
        corners,
        center: {
          x: corners.reduce((sum, corner) => sum + corner.x, 0) / 4,
          y: corners.reduce((sum, corner) => sum + corner.y, 0) / 4,
        },
      }
    }
    this.hooks.onImageScreenFrames(frames)
  }

  /** Cast planar frame corners onto frontmost assembly surfaces. */
  projectImageCornersToSurface(overlay: ImageOverlay): ImageOverlay['surfaceAnchors'] | null {
    const projector = effectiveImageProjector(
      overlay.projector ?? this.createImageProjector(overlay.aspectRatio),
      overlay
    )
    const corners = projectorCorners(projector)
    const anchors = this.projectedImageVisibility().projectToFirstSurface(
      corners,
      projector.direction
    )
    return anchors as ImageOverlay['surfaceAnchors']
  }

  private projectedImageVisibility(): ProjectedImageVisibility {
    const blockers: ProjectionBlocker[] = []
    for (const [instanceIndex, handle] of this.assemblyHandles) {
      if (!this.instanceIsVisible(handle)) continue
      const base = this.instanceMeshes.get(instanceIndex)
      const meshIndex = (base?.userData as { meshIndex?: number } | undefined)?.meshIndex
      const matrix = this.assemblyWorldMatrix(instanceIndex)
      const bvh = meshIndex === undefined ? undefined : this.entries[meshIndex]?.bvh
      if (matrix && bvh) blockers.push({ instanceIndex, matrix, bvh })
    }
    return new ProjectedImageVisibility(blockers, BED_SIZE * 16)
  }

  private rebuildImageCompositeMeshes(): void {
    for (const mesh of this.imageCompositeMeshes.values()) mesh.material.dispose()
    this.imageCompositeMeshes.clear()
    for (const [instanceIndex, base] of this.instanceMeshes) {
      const material = this.makeImageCompositeMaterial()
      const overlay = new THREE.Mesh(base.geometry, material)
      overlay.userData.instanceIndex = instanceIndex
      overlay.userData.assemblyDetail = true
      overlay.userData.assemblyDesiredVisible = false
      overlay.visible = false
      overlay.raycast = () => {}
      overlay.renderOrder = 0.8
      base.add(overlay)
      this.imageCompositeMeshes.set(instanceIndex, overlay)
      this.updateImageAttachmentMatrix(overlay)
    }
    this.rebuildImageOcclusionMeshes()
    this.updateImageCompositeMaterials()
  }

  private removeImageResources(id: number): void {
    this.imageTextures.get(id)?.dispose()
    this.imageTextures.delete(id)
    this.imageTextureUrls.delete(id)
    this.imageLoads.delete(id)
    this.updateImageCompositeMaterials()
  }

  setDocument(doc: Document3MF, colorFor: (meshIndex: number, tri: number) => string): void {
    this.clearDocument()

    this.plateRoots = doc.plates.map((plate, plateIndex) => {
      const root = new THREE.Group()
      root.name = plate.name
      root.userData = { plateIndex }
      this.modelRoot.add(root)
      return root
    })

    this.modelMaterial = new THREE.MeshStandardMaterial({
      vertexColors: true,
      roughness: 0.75,
      metalness: 0.05,
      // Push the solid surface back slightly so the wireframe overlay's
      // lines win the depth test instead of stitching in and out of it.
      polygonOffset: true,
      polygonOffsetFactor: 1,
      polygonOffsetUnits: 1,
    })
    const material = this.modelMaterial

    doc.meshes.forEach((record, meshIndex) => {
      const triCount = record.indices.length / 3
      const positions = new Float32Array(triCount * 9)
      for (let t = 0; t < triCount; t++) {
        for (let v = 0; v < 3; v++) {
          const src = record.indices[t * 3 + v] * 3
          positions[t * 9 + v * 3] = record.positions[src]
          positions[t * 9 + v * 3 + 1] = record.positions[src + 1]
          positions[t * 9 + v * 3 + 2] = record.positions[src + 2]
        }
      }
      const geometry = new THREE.BufferGeometry()
      geometry.setAttribute('position', new THREE.BufferAttribute(positions, 3))
      const colorAttr = new THREE.BufferAttribute(new Float32Array(triCount * 9), 3)
      colorAttr.setUsage(THREE.DynamicDrawUsage)
      geometry.setAttribute('color', colorAttr)
      geometry.computeVertexNormals()
      geometry.computeBoundingSphere()
      // indirect keeps triangle order intact so faceIndex still maps to our
      // paint arrays; without it the BVH build re-sorts the triangles.
      geometry.computeBoundsTree({ indirect: true })

      const centroids = new Float32Array(triCount * 3)
      for (let t = 0; t < triCount; t++) {
        centroids[t * 3] = (positions[t * 9] + positions[t * 9 + 3] + positions[t * 9 + 6]) / 3
        centroids[t * 3 + 1] = (positions[t * 9 + 1] + positions[t * 9 + 4] + positions[t * 9 + 7]) / 3
        centroids[t * 3 + 2] = (positions[t * 9 + 2] + positions[t * 9 + 5] + positions[t * 9 + 8]) / 3
      }

      geometry.computeBoundingBox()
      const entry: MeshEntry = {
        meshIndex,
        triCount,
        geometry,
        colorAttr,
        bvh: geometry.boundsTree as MeshBVH,
        sourcePositions: record.positions,
        sourceIndices: record.indices,
        adjacency: buildAdjacency(record.indices, record.positions.length / 3),
        faceNormals: computeFaceNormals(record.positions, record.indices),
        centroids,
        brushVisitMarks: new Uint16Array(triCount),
        brushVisitId: 0,
        instances: [],
        bboxCenter: geometry.boundingBox!.getCenter(new THREE.Vector3()),
        mirrorMaps: new Map(),
      }
      this.entries.push(entry)
      this.adaptiveRenderer.registerSource({
        meshIndex,
        sourceGeometry: geometry,
        faceNormals: entry.faceNormals,
      })
      this.totalTris += triCount
    })

    doc.instances.forEach((instance, instanceIndex) => {
      const meshIndex = doc.meshes.indexOf(instance.mesh)
      const entry = this.entries[meshIndex]
      const instanceMaterial = material.clone()
      this.instanceMaterials.set(instanceIndex, instanceMaterial)
      const mesh = new THREE.Mesh(entry.geometry, instanceMaterial)
      const instanceMatrix = new THREE.Matrix4()
      if (instance.matrix) {
        const m = instance.matrix
        instanceMatrix.set(
          m[0], m[3], m[6], m[9],
          m[1], m[4], m[7], m[10],
          m[2], m[5], m[8], m[11],
          0, 0, 0, 1
        )
      }
      // Transform around geometry center, not often-distant STL origin.
      const pivot = entry.bboxCenter
      const handle = new THREE.Group()
      handle.matrix.copy(instanceMatrix).multiply(new THREE.Matrix4().makeTranslation(pivot.x, pivot.y, pivot.z))
      const originalMatrix = handle.matrix.clone()
      handle.matrix.decompose(handle.position, handle.quaternion, handle.scale)
      handle.matrixAutoUpdate = true
      handle.userData = {
        instanceIndex,
        plateIndex: instance.plateIndex,
        label: instance.label || `Object ${instanceIndex + 1}`,
        originalMatrix,
        assemblyMatrix: originalMatrix.clone(),
      }
      mesh.position.set(-pivot.x, -pivot.y, -pivot.z)
      mesh.matrixAutoUpdate = true
      mesh.userData = {
        meshIndex,
        instanceIndex,
        plateIndex: instance.plateIndex,
        label: instance.label || `Object ${instanceIndex + 1}`,
      }
      entry.instances.push(mesh)
      this.instanceMeshes.set(instanceIndex, mesh)
      this.assemblyHandles.set(instanceIndex, handle)
      handle.add(mesh)
      ;(this.plateRoots[instance.plateIndex] ?? this.plateRoots[0]).add(handle)

      const wire = new THREE.Mesh(entry.geometry, this.wireMaterial)
      wire.userData.assemblyDetail = true
      wire.userData.assemblyDesiredVisible = this.wireframeOn
      wire.visible = this.wireframeOn
      wire.raycast = () => {} // never intercept paint/hover rays
      wire.renderOrder = 1
      mesh.add(wire)
      this.wireMeshes.push(wire)

      this.adaptiveRenderer.attachInstance(meshIndex, mesh)
    })

    // Center each plate's preview and rest its lowest point on the plane.
    // This parent offset leaves source vertices and paint mappings unchanged.
    for (const root of this.plateRoots) {
      const box = new THREE.Box3().setFromObject(root)
      if (box.isEmpty()) continue
      const center = box.getCenter(new THREE.Vector3())
      root.position.set(BED_SIZE / 2 - center.x, BED_SIZE / 2 - center.y, -box.min.z)
      root.updateMatrixWorld(true)
    }
    this.setPlateVisibility()

    this.rebuildImageCompositeMeshes()

    this.refreshAllColors(colorFor)
    const settings = this.hooks.settings()
    this.setPaintFocus(settings.activeInstance, settings.mode !== 'assemble')
    this.fitView()
    this.updateSymmetryPlane()
    this.updateSectionClipping()
  }

  /** Show one slicer plate on the shared bed and frame it. */
  setActivePlate(index: number): void {
    if (this.plateRoots.length === 0) return
    const next = Math.max(0, Math.min(Math.trunc(index), this.plateRoots.length - 1))
    if (next === this.activePlate && this.plateRoots[next].visible) return
    this.activePlate = next
    this.setPlateVisibility()
    if (this.assemblySelected && !this.instanceIsVisible(this.assemblySelected)) {
      this.selectAssemblyMesh(null)
    }
    this.hideHoverIndicator()
    this.updateSymmetryPlane()
    this.updateSectionClipping()
    this.fitView()
  }

  private setPlateVisibility(): void {
    this.plateRoots.forEach((root, index) => {
      root.visible = index === this.activePlate
    })
    this.updateAssemblyGuides()
    this.updateImageOcclusionScene()
  }

  private activePlateRoot(): THREE.Group | null {
    return this.plateRoots[this.activePlate] ?? null
  }

  setAssemblyState(state: AssemblyState): void {
    this.assemblyEnabled = state.enabled
    this.assemblySnap = state.snap
    this.assemblyGuides = state.guides
    this.assemblyGuideSnap = state.guideSnap
    this.assemblyGhost = state.ghost
    this.assemblyRegistrationMarks = state.registrationMarks === true
    const placeOnFace = state.enabled && state.placeOnFace === true
    const physics = state.enabled && !placeOnFace && state.physics === true
    const physicsWasEnabled = this.assemblyPhysics
    this.assemblyPhysics = physics
    this.assemblyPlaceOnFace = placeOnFace
    this.canvas.classList.toggle('place-on-face', placeOnFace)
    if (!placeOnFace) this.hideSurfaceIndicator()
    if (physicsWasEnabled && !physics) {
      this.finishPhysicsGrab(true, false)
      this.finishPhysicsFall(true)
    }
    this.assemblyLocked = new Set(state.lockedInstances)
    this.assemblyTransformMode = state.transformMode
    this.transformControls.setMode(state.transformMode)
    this.updateAssemblyRotationSnap()
    this.transformControls.enabled = state.enabled && !physics && !placeOnFace

    if (!state.enabled) {
      this.selectAssemblyMesh(null)
    } else {
      this.updateAssemblySelectionVisual()
    }
    this.updateInstanceEmphasis()
    this.updateAssemblyGuides()
  }

  private applyStoredHandleMatrix(handle: THREE.Object3D, matrix: THREE.Matrix4): void {
    matrix.decompose(handle.position, handle.quaternion, handle.scale)
    handle.updateMatrix()
    handle.updateMatrixWorld(true)
  }

  private rememberAssemblyTransform(handle: THREE.Object3D | null): void {
    if (!handle || this.layoutView !== 'assembly') return
    handle.updateMatrix()
    handle.userData.assemblyMatrix = handle.matrix.clone()
    const instanceIndex = (handle.userData as { instanceIndex: number }).instanceIndex
    this.updateImageAttachmentMatrices(instanceIndex)
  }

  private rememberAllAssemblyTransforms(): void {
    if (this.layoutView !== 'assembly') return
    for (const handle of this.assemblyHandles.values()) {
      handle.updateMatrix()
      handle.userData.assemblyMatrix = handle.matrix.clone()
    }
  }

  setLayoutView(view: LayoutView): void {
    if (view === this.layoutView) return
    this.rememberAllAssemblyTransforms()
    this.layoutView = view
    for (const handle of this.assemblyHandles.values()) {
      const matrix = handle.userData[
        view === 'assembly' ? 'assemblyMatrix' : 'originalMatrix'
      ] as THREE.Matrix4 | undefined
      if (matrix) this.applyStoredHandleMatrix(handle, matrix)
    }
    this.selectAssemblyMesh(null)
    this.updateAssemblyGuides()
    this.updateImageAttachmentMatrices()
    this.updateSymmetryPlane()
    this.updateSectionClipping()
    this.fitView()
  }

  setAssemblyTransforms(transforms: readonly number[][]): void {
    for (const [instanceIndex, handle] of this.assemblyHandles) {
      const values = transforms[instanceIndex]
      if (!values || values.length !== 16 || !values.every(Number.isFinite)) continue
      const matrix = new THREE.Matrix4().fromArray(values)
      handle.userData.assemblyMatrix = matrix
      if (this.layoutView === 'assembly') this.applyStoredHandleMatrix(handle, matrix)
    }
    this.updateImageAttachmentMatrices()
    this.updateAssemblySelectionVisual()
    this.updateAssemblyGuides()
    this.notifyAssemblyTransform()
  }

  /** Preview-only exploded pose. Stored assembly transforms stay untouched. */
  setAssemblyExplosion(amount: number): void {
    this.assemblyExplosion = Math.max(0, Math.min(Number.isFinite(amount) ? amount : 0, 1))
    if (this.layoutView !== 'assembly') return
    const center = new THREE.Vector3()
    let count = 0
    for (const handle of this.assemblyHandles.values()) {
      const matrix = handle.userData.assemblyMatrix as THREE.Matrix4 | undefined
      if (!matrix || !this.instanceIsVisible(handle)) continue
      center.add(new THREE.Vector3().setFromMatrixPosition(matrix))
      count++
    }
    if (count > 0) center.multiplyScalar(1 / count)
    for (const handle of this.assemblyHandles.values()) {
      const matrix = handle.userData.assemblyMatrix as THREE.Matrix4 | undefined
      if (!matrix) continue
      const display = matrix.clone()
      if (this.assemblyExplosion > 0) {
        const position = new THREE.Vector3().setFromMatrixPosition(matrix)
        const direction = position.clone().sub(center)
        if (direction.lengthSq() < 1e-8) direction.set((handle.userData.instanceIndex ?? 0) % 2 ? 1 : -1, 0, 0)
        direction.normalize().multiplyScalar(this.assemblyExplosion * 40)
        display.setPosition(position.add(direction))
      }
      this.applyStoredHandleMatrix(handle, display)
    }
    this.updateAssemblyGuides()
    this.updateAssemblySelectionVisual()
  }

  /** Fast AABB seam audit for current assembly pose. */
  assemblyContinuitySummary(toleranceMm = 2): { touchingPairs: number; closestGapMm: number } {
    const boxes = [...this.assemblyHandles.values()]
      .filter((handle) => this.instanceIsVisible(handle))
      .map((handle) => this.assemblyBounds(handle))
    let touchingPairs = 0
    let closestGapMm = Infinity
    const axisGap = (a0: number, a1: number, b0: number, b1: number) =>
      Math.max(0, b0 - a1, a0 - b1)
    for (let a = 0; a < boxes.length; a++) {
      for (let b = a + 1; b < boxes.length; b++) {
        const x = axisGap(boxes[a].min.x, boxes[a].max.x, boxes[b].min.x, boxes[b].max.x)
        const y = axisGap(boxes[a].min.y, boxes[a].max.y, boxes[b].min.y, boxes[b].max.y)
        const z = axisGap(boxes[a].min.z, boxes[a].max.z, boxes[b].min.z, boxes[b].max.z)
        const gap = Math.hypot(x, y, z)
        closestGapMm = Math.min(closestGapMm, gap)
        if (gap <= toleranceMm) touchingPairs++
      }
    }
    return { touchingPairs, closestGapMm: Number.isFinite(closestGapMm) ? closestGapMm : 0 }
  }

  /** Conservative assembly-volume test used by Print Reality hidden-paint audit. */
  findAssemblyHiddenTriangles(
    isPainted: (meshIndex: number, triangleIndex: number) => boolean
  ): Map<number, Set<number>> {
    const instances: { instanceIndex: number; meshIndex: number; matrix: THREE.Matrix4; box: THREE.Box3 }[] = []
    for (const [instanceIndex, handle] of this.assemblyHandles) {
      if (!this.instanceIsVisible(handle)) continue
      const base = this.instanceMeshes.get(instanceIndex)
      const meshIndex = (base?.userData as { meshIndex?: number } | undefined)?.meshIndex
      const matrix = this.assemblyWorldMatrix(instanceIndex)
      const bounds = meshIndex === undefined ? undefined : this.entries[meshIndex]?.geometry.boundingBox
      if (meshIndex === undefined || !matrix || !bounds) continue
      instances.push({ instanceIndex, meshIndex, matrix, box: bounds.clone().applyMatrix4(matrix).expandByScalar(0.02) })
    }
    const hidden = new Map<number, Set<number>>()
    const local = new THREE.Vector3()
    const world = new THREE.Vector3()
    for (const instance of instances) {
      const entry = this.entries[instance.meshIndex]
      for (let triangle = 0; triangle < entry.triCount; triangle++) {
        if (!isPainted(instance.meshIndex, triangle)) continue
        local.fromArray(entry.centroids, triangle * 3)
        world.copy(local).applyMatrix4(instance.matrix)
        const occluded = instances.some((other) =>
          other.instanceIndex !== instance.instanceIndex && other.box.containsPoint(world)
        )
        if (!occluded) continue
        let triangles = hidden.get(instance.meshIndex)
        if (!triangles) hidden.set(instance.meshIndex, triangles = new Set())
        triangles.add(triangle)
      }
    }
    return hidden
  }

  getAssemblyTransforms(): number[][] {
    this.rememberAllAssemblyTransforms()
    const transforms: number[][] = []
    for (const [instanceIndex, handle] of this.assemblyHandles) {
      const matrix = (handle.userData.assemblyMatrix as THREE.Matrix4 | undefined)
        ?? (handle.userData.originalMatrix as THREE.Matrix4)
      transforms[instanceIndex] = matrix.toArray()
    }
    return transforms
  }

  /** Assembly-space transforms used by image projection, even in print layout. */
  getImageBakeInstances(): ImageBakeInstance[] {
    this.rememberAllAssemblyTransforms()
    const instances: ImageBakeInstance[] = []
    for (const [instanceIndex, handle] of this.assemblyHandles) {
      if (!this.instanceIsVisible(handle)) continue
      const base = this.instanceMeshes.get(instanceIndex)
      const matrix = this.assemblyWorldMatrix(instanceIndex)
      const meshIndex = (base?.userData as { meshIndex?: number } | undefined)?.meshIndex
      if (!matrix || meshIndex === undefined) continue
      instances.push({
        meshIndex,
        instanceIndex,
        matrix: matrix.toArray(),
      })
    }
    return instances
  }

  /**
   * Read each projector direction's already-rendered GPU depth map once, then
   * answer millions of export visibility probes with constant-time lookups.
   */
  prepareImageBakeVisibility(): (
    layerId: number,
    targetInstanceIndex: number,
    point: AdaptivePoint,
    projectorDirection: AdaptivePoint
  ) => boolean {
    this.updateImageOcclusionScene()
    const projectorsByLayer = new Map<number, EffectiveImageProjector>()
    for (const overlay of this.imageOverlays) {
      if (!overlay.visible) continue
      const projector = effectiveImageProjector(
        overlay.projector ?? this.createImageProjector(overlay.aspectRatio),
        overlay
      )
      projectorsByLayer.set(overlay.id, projector)
    }
    const depthMaps = this.imageOcclusion.captureDepthMaps(projectorsByLayer)
    const rayVisibility = this.prepareImageBakeRayVisibility()

    return (layerId, targetInstanceIndex, point, projectorDirection) => {
      const depthMap = depthMaps.get(layerId)
      return depthMap
        ? depthMapPointVisible(depthMap, point)
        : rayVisibility(targetInstanceIndex, point, projectorDirection)
    }
  }

  /** Cached-transform fallback for WebGL implementations without readback. */
  private prepareImageBakeRayVisibility(): (
    targetInstanceIndex: number,
    point: AdaptivePoint,
    projectorDirection: AdaptivePoint
  ) => boolean {
    const visibility = this.projectedImageVisibility()
    return (targetInstanceIndex, point, projectorDirection) =>
      visibility.sampleVisible(targetInstanceIndex, point, projectorDirection)
  }

  /** CPU equivalent of projector depth-map test for exported image samples. */
  imageBakeSampleVisible(
    targetInstanceIndex: number,
    point: AdaptivePoint,
    projectorDirection: AdaptivePoint
  ): boolean {
    return this.prepareImageBakeRayVisibility()(
      targetInstanceIndex,
      point,
      projectorDirection
    )
  }

  private selectAssemblyMesh(mesh: THREE.Object3D | null): void {
    if (this.assemblySelected === mesh) {
      this.updateAssemblySelectionVisual()
      return
    }
    this.assemblySelected = mesh
    this.transformControls.detach()
    this.transformHelper.visible = false
    this.assemblySelectionBox.visible = false

    if (mesh && this.assemblyEnabled) {
      const instanceIndex = (mesh.userData as { instanceIndex: number }).instanceIndex
      if (!this.assemblyLocked.has(instanceIndex) && !this.assemblyPhysics && !this.assemblyPlaceOnFace) {
        this.transformControls.attach(mesh)
        this.transformHelper.visible = true
      }
      this.assemblySelectionBox.setFromObject(mesh)
      this.assemblySelectionBox.visible = true
    }
    this.updateInstanceEmphasis()
    this.updateAssemblyGuides()
    this.hooks.onAssemblySelection(
      mesh ? (mesh.userData as { instanceIndex: number }).instanceIndex : null
    )
    this.notifyAssemblyTransform()
  }

  setAssemblySelection(instanceIndex: number | null): void {
    const mesh = instanceIndex === null ? null : this.assemblyHandles.get(instanceIndex) ?? null
    this.selectAssemblyMesh(mesh)
  }

  private placeAssemblyHitOnFace(hit: THREE.Intersection): boolean {
    if (!this.assemblyEnabled || !this.assemblyPlaceOnFace || !hit.face) return false
    const mesh = hit.object as THREE.Mesh
    const instanceIndex = (mesh.userData as { instanceIndex?: number }).instanceIndex
    if (instanceIndex === undefined || this.assemblyLocked.has(instanceIndex)) return false
    const handle = this.assemblyHandles.get(instanceIndex)
    if (!handle) return false

    mesh.updateMatrixWorld(true)
    const faceNormalWorld = hit.face.normal.clone().transformDirection(mesh.matrixWorld)
    this.selectAssemblyMesh(handle)
    this.hooks.onAssemblyEditStart()
    const placed = layObjectFaceOnBuildPlate(handle, faceNormalWorld)
    if (placed) {
      this.rememberAssemblyTransform(handle)
      this.updateAssemblySelectionVisual()
      this.updateAssemblyGuides()
      this.notifyAssemblyTransform()
    }
    this.hooks.onAssemblyEditEnd('Lay part on face')
    if (!placed) return false

    this.assemblyPlaceOnFace = false
    this.canvas.classList.remove('place-on-face')
    this.hideSurfaceIndicator()
    this.updateAssemblySelectionVisual()
    this.hooks.onAssemblyPlaceOnFaceComplete()
    return true
  }

  private notifyAssemblyTransform(): void {
    const selected = this.assemblySelected
    if (!selected) return
    const clean = (value: number) => Math.round(value * 1000) / 1000
    this.hooks.onAssemblyTransform({
      positionMm: {
        x: clean(selected.position.x),
        y: clean(selected.position.y),
        z: clean(selected.position.z),
      },
      rotationDeg: {
        x: clean(THREE.MathUtils.radToDeg(selected.rotation.x)),
        y: clean(THREE.MathUtils.radToDeg(selected.rotation.y)),
        z: clean(THREE.MathUtils.radToDeg(selected.rotation.z)),
      },
    })
  }

  setAssemblyTransform(transform: AssemblyTransform): void {
    const selected = this.assemblySelected
    if (!selected || !this.assemblyEnabled) return
    const instanceIndex = (selected.userData as { instanceIndex: number }).instanceIndex
    if (this.assemblyLocked.has(instanceIndex)) return
    const values = [
      transform.positionMm.x,
      transform.positionMm.y,
      transform.positionMm.z,
      transform.rotationDeg.x,
      transform.rotationDeg.y,
      transform.rotationDeg.z,
    ]
    if (!values.every(Number.isFinite)) {
      this.notifyAssemblyTransform()
      return
    }
    selected.position.set(
      transform.positionMm.x,
      transform.positionMm.y,
      transform.positionMm.z
    )
    selected.rotation.set(
      THREE.MathUtils.degToRad(transform.rotationDeg.x),
      THREE.MathUtils.degToRad(transform.rotationDeg.y),
      THREE.MathUtils.degToRad(transform.rotationDeg.z)
    )
    selected.updateMatrix()
    selected.updateMatrixWorld(true)
    this.rememberAssemblyTransform(selected)
    this.updateAssemblySelectionVisual()
    this.notifyAssemblyTransform()
  }

  /** Orca-style arrow-key movement in world or camera space. */
  nudgeAssemblySelection(x: number, y: number, cameraSpace = false): boolean {
    const selected = this.assemblySelected
    if (!selected || !this.assemblyEnabled) return false
    const instanceIndex = (selected.userData as { instanceIndex: number }).instanceIndex
    if (this.assemblyLocked.has(instanceIndex)) return false

    const delta = new THREE.Vector3()
    if (cameraSpace) {
      this.camera.updateMatrixWorld(true)
      const right = new THREE.Vector3(1, 0, 0).applyQuaternion(this.camera.quaternion).normalize()
      const up = new THREE.Vector3(0, 1, 0).applyQuaternion(this.camera.quaternion).normalize()
      delta.addScaledVector(right, x).addScaledVector(up, y)
    } else {
      delta.set(x, y, 0)
    }

    const worldPosition = selected.getWorldPosition(new THREE.Vector3()).add(delta)
    selected.position.copy(selected.parent?.worldToLocal(worldPosition) ?? worldPosition)
    selected.updateMatrix()
    selected.updateMatrixWorld(true)
    this.rememberAssemblyTransform(selected)
    this.updateAssemblySelectionVisual()
    this.notifyAssemblyTransform()
    return true
  }

  private updateAssemblyRotationSnap(): void {
    const interval =
      this.assemblyEnabled && this.assemblyTransformMode === 'rotate' && this.assemblyShiftPressed
        ? THREE.MathUtils.degToRad(15)
        : null
    this.transformControls.setRotationSnap(interval)
  }

  private onModifierKey = (event: KeyboardEvent): void => {
    if (event.code === 'Space') {
      const pressed = event.type === 'keydown'
      const target = event.target as HTMLElement | null
      const editing =
        target instanceof HTMLInputElement ||
        target instanceof HTMLTextAreaElement ||
        target instanceof HTMLSelectElement ||
        Boolean(target?.isContentEditable)
      if (pressed && editing) return
      if (pressed) event.preventDefault()
      if (pressed === this.spacePanPressed) return
      this.spacePanPressed = pressed
      this.canvas.classList.toggle('space-pan-ready', pressed)
      if (pressed) {
        this.pendingHover = null
        this.hideBrushCursor()
        this.hideHoverIndicator()
      }
      return
    }
    if (event.key !== 'Shift') return
    const pressed = event.type === 'keydown'
    if (pressed === this.assemblyShiftPressed) return
    this.assemblyShiftPressed = pressed
    this.updateAssemblyRotationSnap()
  }

  private onAssemblyWindowBlur = (): void => {
    if (this.assemblyShiftPressed) {
      this.assemblyShiftPressed = false
      this.updateAssemblyRotationSnap()
    }
    this.spacePanPressed = false
    this.canvas.classList.remove('space-pan-ready', 'space-pan-active')
  }

  private updateAssemblySelectionVisual(): void {
    const mesh = this.assemblySelected
    if (!this.assemblyEnabled || !mesh || !this.instanceIsVisible(mesh)) {
      this.assemblySelectionBox.visible = false
      return
    }
    const instanceIndex = (mesh.userData as { instanceIndex: number }).instanceIndex
    const locked = this.assemblyLocked.has(instanceIndex)
    if (locked || this.assemblyPhysics || this.assemblyPlaceOnFace) {
      this.transformControls.detach()
      this.transformHelper.visible = false
    } else if (this.transformControls.object !== mesh) {
      this.transformControls.attach(mesh)
      this.transformHelper.visible = true
    }
    const lineMaterial = this.assemblySelectionBox.material as THREE.LineBasicMaterial
    lineMaterial.color.set(locked ? 0xf0aa3c : 0x62a8ff)
    this.assemblySelectionBox.setFromObject(mesh)
    this.assemblySelectionBox.visible = true
  }

  private updatePlaceOnFaceIndicator(clientX: number, clientY: number): void {
    const hit = this.assemblyRaycastAt(clientX, clientY)
    const instanceIndex = hit
      ? ((hit.object.userData as { instanceIndex?: number }).instanceIndex ?? null)
      : null
    const mesh = hit?.object as THREE.Mesh | undefined
    const meshIndex = mesh
      ? ((mesh.userData as { meshIndex?: number }).meshIndex ?? null)
      : null
    const faceIndex = hit?.faceIndex ?? null
    if (
      !hit?.face ||
      !mesh ||
      instanceIndex === null ||
      meshIndex === null ||
      faceIndex === null ||
      this.assemblyLocked.has(instanceIndex)
    ) {
      this.hideSurfaceIndicator()
      return
    }

    if (
      this.assemblyFaceHighlightMesh === mesh &&
      this.assemblyFaceHighlightTriangles.has(faceIndex)
    ) {
      this.hoverRing.visible = false
      this.hoverSphere.visible = false
      this.assemblyFaceHighlight.visible = true
      this.hoverOnSurface = true
      return
    }

    const entry = this.entries[meshIndex]
    const region = entry
      ? buildFaceHighlightRegion(
          faceIndex,
          entry.sourcePositions,
          entry.sourceIndices,
          entry.adjacency,
          entry.faceNormals
        )
      : null
    if (!region) {
      this.hideSurfaceIndicator()
      return
    }

    const fillGeometry = new THREE.BufferGeometry()
    fillGeometry.setAttribute('position', new THREE.BufferAttribute(region.fillPositions, 3))
    this.assemblyFaceFill.geometry.dispose()
    this.assemblyFaceFill.geometry = fillGeometry

    const edgeGeometry = new LineSegmentsGeometry()
    edgeGeometry.setPositions(region.edgePositions)
    this.assemblyFaceEdges.geometry.dispose()
    this.assemblyFaceEdges.geometry = edgeGeometry

    mesh.add(this.assemblyFaceHighlight)
    this.assemblyFaceHighlight.position.set(0, 0, 0)
    this.assemblyFaceHighlight.quaternion.identity()
    this.assemblyFaceHighlight.scale.set(1, 1, 1)
    this.assemblyFaceHighlightMesh = mesh
    this.assemblyFaceHighlightTriangles = new Set(region.triangles)
    this.hoverSphere.visible = false
    this.hoverRing.visible = false
    this.assemblyFaceHighlight.visible = true
    this.hoverOnSurface = true
  }

  /** Ghost non-target parts in assembly or single-object paint mode. */
  private updateInstanceEmphasis(): void {
    const selectedIndex = this.assemblySelected
      ? (this.assemblySelected.userData as { instanceIndex: number }).instanceIndex
      : null
    for (const [instanceIndex, material] of this.instanceMaterials) {
      const emphasis = instanceEmphasis(instanceIndex, {
        assemblyEnabled: this.assemblyEnabled,
        assemblyGhost: this.assemblyGhost,
        assemblySelectedInstance: selectedIndex,
        paintFocusEnabled: this.paintFocusEnabled,
        paintFocusInstance: this.paintFocusInstance,
      })
      const ghost = emphasis !== 'solid'
      const opacity = emphasis === 'assembly-ghost' ? 0.16 : emphasis === 'paint-ghost' ? 0.14 : 1
      if (material.transparent === ghost && material.opacity === opacity) continue
      material.transparent = ghost
      material.opacity = opacity
      material.depthWrite = !ghost
      material.needsUpdate = true
    }
    for (const [instanceIndex, handle] of this.assemblyHandles) {
      const ghost = instanceEmphasis(instanceIndex, {
        assemblyEnabled: this.assemblyEnabled,
        assemblyGhost: this.assemblyGhost,
        assemblySelectedInstance: selectedIndex,
        paintFocusEnabled: this.paintFocusEnabled,
        paintFocusInstance: this.paintFocusInstance,
      }) !== 'solid'
      handle.traverse((object) => {
        if (!object.userData.assemblyDetail) return
        const desired = object.userData.assemblyDesiredVisible ?? object.visible
        object.userData.assemblyDesiredVisible = desired
        object.visible = desired && !ghost
      })
    }
  }

  setPaintFocus(instance: number | 'all', enabled: boolean): void {
    this.paintFocusInstance = typeof instance === 'number' ? instance : null
    this.paintFocusEnabled = enabled && this.paintFocusInstance !== null
    this.updateInstanceEmphasis()
  }

  private instanceIsGhosted(instanceIndex: number): boolean {
    const selectedIndex = this.assemblySelected
      ? (this.assemblySelected.userData as { instanceIndex: number }).instanceIndex
      : null
    return instanceEmphasis(instanceIndex, {
      assemblyEnabled: this.assemblyEnabled,
      assemblyGhost: this.assemblyGhost,
      assemblySelectedInstance: selectedIndex,
      paintFocusEnabled: this.paintFocusEnabled,
      paintFocusInstance: this.paintFocusInstance,
    }) !== 'solid'
  }

  private setAssemblyDetailVisibility(object: THREE.Object3D, visible: boolean): void {
    object.userData.assemblyDesiredVisible = visible
    let parent: THREE.Object3D | null = object
    let instanceIndex: number | null = null
    while (parent) {
      if (typeof parent.userData.instanceIndex === 'number') {
        instanceIndex = parent.userData.instanceIndex
        break
      }
      parent = parent.parent
    }
    const ghost = instanceIndex !== null && this.instanceIsGhosted(instanceIndex)
    object.visible = visible && !ghost
  }

  private assemblyRaycastAt(clientX: number, clientY: number): THREE.Intersection | null {
    const rect = this.canvasRect
    this.rayNdc.set(
      ((clientX - rect.left) / rect.width) * 2 - 1,
      -((clientY - rect.top) / rect.height) * 2 + 1
    )
    this.raycaster.setFromCamera(this.rayNdc, this.camera)
    const targets = [...this.instanceMeshes.values()].filter((mesh) => this.instanceIsVisible(mesh))
    this.raycaster.firstHitOnly = true
    return this.raycaster.intersectObjects(targets, false)[0] ?? null
  }

  private selectObjectAt(clientX: number, clientY: number): boolean {
    const hit = this.assemblyRaycastAt(clientX, clientY)
    const instanceIndex = hit
      ? (hit.object.userData as { instanceIndex?: number }).instanceIndex
      : undefined
    if (instanceIndex === undefined) return false
    this.hooks.onObjectSelection(instanceIndex)
    return true
  }

  private hideObjectHover(): void {
    this.pendingObjectHover = null
    this.objectHoverTarget = null
    this.objectHoverOutline.visible = false
    this.objectHoverDepth.visible = false
  }

  private updateObjectHover(clientX: number, clientY: number): void {
    const hit = this.assemblyRaycastAt(clientX, clientY)
    if (!hit || !(hit.object instanceof THREE.Mesh)) {
      this.hideObjectHover()
      return
    }
    const mesh = hit.object
    if (this.objectHoverTarget === mesh && this.objectHoverOutline.visible) return

    const geometry = mesh.geometry as THREE.BufferGeometry
    const center = geometry.boundingBox?.getCenter(new THREE.Vector3()) ?? new THREE.Vector3()
    const radius = Math.max(geometry.boundingSphere?.radius ?? 1, 1e-3)
    const worldScale = new THREE.Vector3().setFromMatrixScale(mesh.matrixWorld)
    const worldRadius = radius * Math.max(Math.abs(worldScale.x), Math.abs(worldScale.y), Math.abs(worldScale.z), 1e-3)
    const expandWorld = Math.max(this.worldPerPx(hit.distance) * 1.6, 0.08)
    const scale = 1 + Math.min(expandWorld / worldRadius, 0.035)
    const expansion = new THREE.Matrix4()
      .makeTranslation(center.x, center.y, center.z)
      .multiply(new THREE.Matrix4().makeScale(scale, scale, scale))
      .multiply(new THREE.Matrix4().makeTranslation(-center.x, -center.y, -center.z))

    this.objectHoverOutline.geometry = geometry
    this.objectHoverOutline.matrix.copy(mesh.matrixWorld).multiply(expansion)
    this.objectHoverOutline.visible = true
    this.objectHoverDepth.geometry = geometry
    this.objectHoverDepth.matrix.copy(mesh.matrixWorld)
    this.objectHoverDepth.visible = true
    this.objectHoverTarget = mesh
  }

  private processObjectHover(): void {
    if (this.hooks.settings().mode !== 'orbit') {
      if (this.objectHoverOutline.visible) this.hideObjectHover()
      return
    }
    const pending = this.pendingObjectHover
    if (!pending) return
    this.pendingObjectHover = null
    this.updateObjectHover(pending.x, pending.y)
  }

  private startPhysicsGrab(hit: THREE.Intersection, event: PointerEvent): boolean {
    if (!this.assemblyPhysics || this.physicsGrab || event.button !== 0) return false
    const instanceIndex = (hit.object.userData as { instanceIndex?: number }).instanceIndex
    const handle = instanceIndex === undefined ? undefined : this.assemblyHandles.get(instanceIndex)
    if (!handle || this.assemblyLocked.has(instanceIndex!)) return false
    this.finishPhysicsFall(true)
    this.selectAssemblyMesh(handle)
    handle.updateMatrixWorld(true)
    const localPoint = handle.worldToLocal(hit.point.clone())
    const normal = this.camera.getWorldDirection(new THREE.Vector3()).normalize()
    this.physicsGrab = {
      pointerId: event.pointerId,
      handle,
      localPoint,
      target: hit.point.clone(),
      dragPlane: new THREE.Plane().setFromNormalAndCoplanarPoint(normal, hit.point),
      linearVelocity: new THREE.Vector3(),
      angularVelocity: new THREE.Vector3(),
      lastTime: performance.now(),
    }
    this.physicsGrabMarker.position.copy(hit.point)
    this.physicsGrabMarker.visible = true
    this.controls.enabled = false
    this.hooks.onAssemblyEditStart()
    try {
      this.canvas.setPointerCapture(event.pointerId)
    } catch {
      // Synthetic pointers still get physics motion without capture.
    }
    return true
  }

  private movePhysicsTarget(event: PointerEvent): void {
    const grab = this.physicsGrab
    if (!grab || event.pointerId !== grab.pointerId) return
    const rect = this.canvasRect
    this.rayNdc.set(
      ((event.clientX - rect.left) / rect.width) * 2 - 1,
      -((event.clientY - rect.top) / rect.height) * 2 + 1
    )
    this.raycaster.setFromCamera(this.rayNdc, this.camera)
    const point = this.raycaster.ray.intersectPlane(grab.dragPlane, new THREE.Vector3())
    if (!point) return
    grab.target.copy(point)
    this.physicsGrabMarker.position.copy(point)
  }

  private translateHandleWorld(handle: THREE.Object3D, delta: THREE.Vector3): void {
    const world = handle.getWorldPosition(new THREE.Vector3()).add(delta)
    handle.position.copy(handle.parent?.worldToLocal(world) ?? world)
    handle.updateMatrix()
    handle.updateMatrixWorld(true)
  }

  private updatePhysicsGrab(): void {
    const grab = this.physicsGrab
    if (!grab || !this.assemblyPhysics || !this.assemblyEnabled) return
    const now = performance.now()
    const dt = Math.min(Math.max((now - grab.lastTime) / 1000, 1 / 240), 0.05) * PHYSICS_TIME_SCALE
    grab.lastTime = now
    const handle = grab.handle
    handle.updateMatrixWorld(true)
    const previousPosition = handle.getWorldPosition(new THREE.Vector3())

    const pivot = handle.localToWorld(grab.localPoint.clone())
    const center = this.assemblyBounds(handle).getCenter(new THREE.Vector3())
    const radius = center.clone().sub(pivot)
    const gravity = new THREE.Vector3(0, 0, -1)
    const torque = radius.clone().cross(gravity)
      .multiplyScalar(55 / Math.max(radius.lengthSq(), 25))
    grab.angularVelocity.addScaledVector(torque, dt)
    grab.angularVelocity.multiplyScalar(Math.exp(-2.2 * dt))
    const speed = grab.angularVelocity.length()
    if (speed > 1e-5) {
      const deltaRotation = new THREE.Quaternion().setFromAxisAngle(
        grab.angularVelocity.clone().normalize(),
        Math.min(speed * dt, 0.18)
      )
      handle.quaternion.premultiply(deltaRotation).normalize()
      handle.updateMatrix()
      handle.updateMatrixWorld(true)
    }

    // Elastic point constraint: collision response can win without jittering.
    const movedPivot = handle.localToWorld(grab.localPoint.clone())
    const tether = grab.target.clone().sub(movedPivot).multiplyScalar(Math.min(1, dt * 32))
    this.translateHandleWorld(handle, tether)

    const moving = this.assemblyBounds(handle)
    const obstacles = [...this.assemblyHandles.values()]
      .filter((other) => other !== handle && this.instanceIsVisible(other))
      .map((other) => this.assemblyBounds(other))
    const correction = assemblyCollisionCorrection(moving, obstacles, 0)
    if (hasPhysicsCorrection(correction)) {
      this.translateHandleWorld(handle, new THREE.Vector3(correction.x, correction.y, correction.z))
      grab.angularVelocity.multiplyScalar(0.28)
    }

    const frameVelocity = handle.getWorldPosition(new THREE.Vector3())
      .sub(previousPosition)
      .divideScalar(Math.max(dt, 1e-6))
    grab.linearVelocity.lerp(frameVelocity, 0.35).clampLength(0, 650)

    this.rememberAssemblyTransform(handle)
    this.notifyAssemblyTransform()
  }

  private finishPhysicsGrab(commit: boolean, settleAfterRelease = false): void {
    const grab = this.physicsGrab
    if (!grab) return
    this.physicsGrab = null
    this.physicsGrabMarker.visible = false
    this.controls.enabled = true
    if (commit && settleAfterRelease && this.assemblyPhysics && this.assemblyEnabled) {
      this.physicsFall = {
        handle: grab.handle,
        velocity: grab.linearVelocity.clone().clampLength(0, 650),
        angularVelocity: grab.angularVelocity.clone().clampLength(0, 8),
        colliderPoints: this.physicsColliderPoints(grab.handle),
        lastTime: performance.now(),
        stableFrames: 0,
        age: 0,
      }
      return
    }
    if (commit) {
      this.rememberAssemblyTransform(grab.handle)
      this.updateAssemblySelectionVisual()
      this.notifyAssemblyTransform()
    }
    this.hooks.onAssemblyEditEnd()
  }

  private updatePhysicsFall(): void {
    const fall = this.physicsFall
    if (!fall || !this.assemblyPhysics || !this.assemblyEnabled) return
    const instanceIndex = (fall.handle.userData as { instanceIndex: number }).instanceIndex
    if (this.assemblyLocked.has(instanceIndex)) {
      this.finishPhysicsFall(true)
      return
    }
    const now = performance.now()
    const frameDt = Math.min(Math.max((now - fall.lastTime) / 1000, 1 / 240), 0.05) * PHYSICS_TIME_SCALE
    fall.lastTime = now
    fall.age += frameDt

    const substeps = Math.max(2, Math.min(8, Math.ceil(frameDt / PHYSICS_MAX_SUBSTEP_S)))
    const dt = frameDt / substeps
    let collided = false
    for (let step = 0; step < substeps; step++) {
      fall.velocity.z -= PHYSICS_GRAVITY_MM_S2 * dt
      const airDrag = Math.exp(-0.18 * dt)
      fall.velocity.x *= airDrag
      fall.velocity.y *= airDrag
      this.translateHandleWorld(fall.handle, fall.velocity.clone().multiplyScalar(dt))

      fall.angularVelocity.multiplyScalar(Math.exp(-0.48 * dt))
      const angularSpeed = fall.angularVelocity.length()
      if (angularSpeed > 1e-5) {
        const rotation = new THREE.Quaternion().setFromAxisAngle(
          fall.angularVelocity.clone().normalize(),
          Math.min(angularSpeed * dt, 0.12)
        )
        fall.handle.quaternion.premultiply(rotation).normalize()
        fall.handle.updateMatrix()
        fall.handle.updateMatrixWorld(true)
      }

      const moving = this.assemblyBounds(fall.handle)
      const obstacles = [...this.assemblyHandles.values()]
        .filter((other) => other !== fall.handle && this.instanceIsVisible(other))
        .map((other) => this.assemblyBounds(other))
      const correction = assemblyCollisionCorrection(moving, obstacles, 0)
      if (!hasPhysicsCorrection(correction)) continue
      collided = true
      this.translateHandleWorld(
        fall.handle,
        new THREE.Vector3(correction.x, correction.y, correction.z)
      )
      this.applyPhysicsImpact(fall, dominantCollisionNormal(correction))
    }

    const resting = collided &&
      fall.velocity.length() < 14 &&
      fall.angularVelocity.length() < 0.12
    fall.stableFrames = resting ? fall.stableFrames + 1 : 0

    this.rememberAssemblyTransform(fall.handle)
    this.notifyAssemblyTransform()
    if (fall.stableFrames >= 10 || fall.age >= 6) this.finishPhysicsFall(true)
  }

  /** Sparse local-space surface sample: cheap contact torque on dense meshes. */
  private physicsColliderPoints(handle: THREE.Group, maxPoints = 240): THREE.Vector3[] {
    const instanceIndex = (handle.userData as { instanceIndex: number }).instanceIndex
    const mesh = this.instanceMeshes.get(instanceIndex)
    const position = mesh?.geometry.getAttribute('position')
    if (!mesh || !position) return [new THREE.Vector3()]
    handle.updateMatrixWorld(true)
    mesh.updateMatrixWorld(true)
    const points: THREE.Vector3[] = []
    const stride = Math.max(1, Math.ceil(position.count / maxPoints))
    const extrema = [0, 0, 0, 0, 0, 0]
    const values = [Infinity, -Infinity, Infinity, -Infinity, Infinity, -Infinity]
    for (let index = 0; index < position.count; index += stride) {
      const point = new THREE.Vector3().fromBufferAttribute(position, index)
      mesh.localToWorld(point)
      handle.worldToLocal(point)
      points.push(point)
    }
    // Preserve exact support extremes even when sampling very dense geometry.
    for (let index = 0; index < position.count; index++) {
      const x = position.getX(index)
      const y = position.getY(index)
      const z = position.getZ(index)
      const candidates = [x, x, y, y, z, z]
      for (let axis = 0; axis < 6; axis++) {
        const better = axis % 2 === 0 ? candidates[axis] < values[axis] : candidates[axis] > values[axis]
        if (!better) continue
        values[axis] = candidates[axis]
        extrema[axis] = index
      }
    }
    for (const index of new Set(extrema)) {
      const point = new THREE.Vector3().fromBufferAttribute(position, index)
      mesh.localToWorld(point)
      handle.worldToLocal(point)
      points.push(point)
    }
    return points
  }

  private physicsSupportPoint(fall: PhysicsFallState, normal: THREE.Vector3): THREE.Vector3 {
    const worldPoints = fall.colliderPoints.map((point) => fall.handle.localToWorld(point.clone()))
    let minimum = Infinity
    for (const point of worldPoints) minimum = Math.min(minimum, point.dot(normal))
    const support = new THREE.Vector3()
    let count = 0
    for (const point of worldPoints) {
      if (point.dot(normal) > minimum + 0.75) continue
      support.add(point)
      count++
    }
    return count > 0 ? support.multiplyScalar(1 / count) : worldPoints[0]
  }

  private applyPhysicsImpact(fall: PhysicsFallState, normalValue: { x: number; y: number; z: number }): void {
    const normal = new THREE.Vector3(normalValue.x, normalValue.y, normalValue.z)
    const incomingSpeed = Math.max(0, -fall.velocity.dot(normal))
    const contact = this.physicsSupportPoint(fall, normal)
    const bounds = this.assemblyBounds(fall.handle)
    const center = bounds.getCenter(new THREE.Vector3())
    const radius = contact.sub(center)
    const size = bounds.getSize(new THREE.Vector3())
    const inertia = Math.max(25, size.lengthSq() * 0.16)

    const resolved = resolveLinearImpact(fall.velocity, normal, 0.1, 0.3)
    fall.velocity.set(resolved.x, resolved.y, resolved.z)
    if (incomingSpeed > 0.25) {
      const impulse = normal.clone().multiplyScalar(incomingSpeed * 1.1)
      const impactTorque = radius.clone().cross(impulse).multiplyScalar(0.075 / inertia)
      fall.angularVelocity.add(impactTorque)
    }

    // Sliding becomes rolling; offset supports create natural tipping torque.
    const tangent = fall.velocity.clone().sub(normal.clone().multiplyScalar(fall.velocity.dot(normal)))
    const contactRadius = Math.max(radius.length(), 2)
    fall.angularVelocity.add(
      normal.clone().cross(tangent).multiplyScalar(0.42 / contactRadius)
    )
    fall.angularVelocity.multiplyScalar(0.92).clampLength(0, 12)
  }

  private finishPhysicsFall(commit: boolean): void {
    const fall = this.physicsFall
    if (!fall) return
    this.physicsFall = null
    this.controls.enabled = true
    if (commit) {
      this.rememberAssemblyTransform(fall.handle)
      this.updateAssemblySelectionVisual()
      this.notifyAssemblyTransform()
    }
    this.hooks.onAssemblyEditEnd()
  }

  resetAssemblySelection(): void {
    const mesh = this.assemblySelected
    const original = mesh?.userData.originalMatrix as THREE.Matrix4 | undefined
    if (!mesh || !original) return
    original.decompose(mesh.position, mesh.quaternion, mesh.scale)
    mesh.updateMatrix()
    mesh.updateMatrixWorld(true)
    this.rememberAssemblyTransform(mesh)
    this.updateAssemblySelectionVisual()
    this.notifyAssemblyTransform()
  }

  resetAssemblyAll(): void {
    for (const mesh of this.assemblyHandles.values()) {
      const original = mesh.userData.originalMatrix as THREE.Matrix4 | undefined
      if (!original) continue
      original.decompose(mesh.position, mesh.quaternion, mesh.scale)
      mesh.updateMatrix()
      mesh.updateMatrixWorld(true)
      this.rememberAssemblyTransform(mesh)
    }
    this.updateAssemblySelectionVisual()
    this.updateAssemblyGuides()
    this.notifyAssemblyTransform()
  }

  private assemblyBounds(handle: THREE.Object3D): THREE.Box3 {
    const instanceIndex = (handle.userData as { instanceIndex: number }).instanceIndex
    const mesh = this.instanceMeshes.get(instanceIndex)
    handle.updateMatrixWorld(true)
    return new THREE.Box3().setFromObject(mesh ?? handle)
  }

  /** Dotted target bounds: outer face edges plus center axes, extended into space. */
  private updateAssemblyGuides(): void {
    const selected = this.assemblySelected
    if (!this.assemblyGuides || !this.assemblyEnabled || !selected) {
      this.assemblyGuideLines.visible = false
      return
    }

    const positions: number[] = []
    const pushLine = (a: THREE.Vector3, b: THREE.Vector3) => {
      positions.push(a.x, a.y, a.z, b.x, b.y, b.z)
    }
    for (const other of this.assemblyHandles.values()) {
      if (other === selected || !this.instanceIsVisible(other)) continue
      const box = this.assemblyBounds(other)
      if (box.isEmpty()) continue
      const size = box.getSize(new THREE.Vector3())
      const center = box.getCenter(new THREE.Vector3())
      const extension = Math.max(15, size.length() * 0.3)
      const x0 = box.min.x - extension
      const x1 = box.max.x + extension
      const y0 = box.min.y - extension
      const y1 = box.max.y + extension
      const z0 = box.min.z - extension
      const z1 = box.max.z + extension

      for (const y of [box.min.y, box.max.y]) {
        for (const z of [box.min.z, box.max.z]) {
          pushLine(new THREE.Vector3(x0, y, z), new THREE.Vector3(x1, y, z))
        }
      }
      for (const x of [box.min.x, box.max.x]) {
        for (const z of [box.min.z, box.max.z]) {
          pushLine(new THREE.Vector3(x, y0, z), new THREE.Vector3(x, y1, z))
        }
      }
      for (const x of [box.min.x, box.max.x]) {
        for (const y of [box.min.y, box.max.y]) {
          pushLine(new THREE.Vector3(x, y, z0), new THREE.Vector3(x, y, z1))
        }
      }
      pushLine(new THREE.Vector3(x0, center.y, center.z), new THREE.Vector3(x1, center.y, center.z))
      pushLine(new THREE.Vector3(center.x, y0, center.z), new THREE.Vector3(center.x, y1, center.z))
      pushLine(new THREE.Vector3(center.x, center.y, z0), new THREE.Vector3(center.x, center.y, z1))
      if (this.assemblyRegistrationMarks) {
        const mark = Math.max(2, Math.min(6, size.length() * 0.04))
        for (const z of [box.min.z, box.max.z]) {
          pushLine(new THREE.Vector3(center.x - mark, center.y, z), new THREE.Vector3(center.x + mark, center.y, z))
          pushLine(new THREE.Vector3(center.x, center.y - mark, z), new THREE.Vector3(center.x, center.y + mark, z))
        }
      }
    }

    const geometry = new THREE.BufferGeometry()
    geometry.setAttribute('position', new THREE.Float32BufferAttribute(positions, 3))
    this.assemblyGuideLines.geometry.dispose()
    this.assemblyGuideLines.geometry = geometry
    this.assemblyGuideLines.computeLineDistances()
    this.assemblyGuideLines.visible = positions.length > 0
  }

  /** Align selected min/center/max X/Y planes to dotted target face lines. */
  snapAssemblyToFaceLines(maxDistance = 20): boolean {
    const selected = this.assemblySelected
    if (!selected) return false
    const selectedIndex = (selected.userData as { instanceIndex: number }).instanceIndex
    if (this.assemblyLocked.has(selectedIndex)) return false

    const selectedBox = this.assemblyBounds(selected)
    const otherBoxes: THREE.Box3[] = []
    for (const other of this.assemblyHandles.values()) {
      if (other === selected || !this.instanceIsVisible(other)) continue
      otherBoxes.push(this.assemblyBounds(other))
    }
    const snap = findFaceLineSnap(selectedBox, otherBoxes, maxDistance, ['x', 'y'])
    if (!snap) return false

    const worldPosition = selected.getWorldPosition(new THREE.Vector3())
    for (const match of snap.matches) worldPosition[match.axis] += match.delta
    selected.position.copy(selected.parent?.worldToLocal(worldPosition) ?? worldPosition)
    selected.updateMatrix()
    selected.updateMatrixWorld(true)
    this.rememberAssemblyTransform(selected)
    this.updateAssemblySelectionVisual()
    this.notifyAssemblyTransform()
    return true
  }

  /** Axis-aligned contact snap. Best for cases, lids, panels, and split prints. */
  snapAssemblySelection(maxDistance = 30): boolean {
    const selected = this.assemblySelected
    if (!selected) return false
    const selectedIndex = (selected.userData as { instanceIndex: number }).instanceIndex
    if (this.assemblyLocked.has(selectedIndex)) return false

    selected.updateMatrixWorld(true)
    const selectedBox = new THREE.Box3().setFromObject(selected)
    const otherBoxes: THREE.Box3[] = []
    for (const other of this.assemblyHandles.values()) {
      if (other === selected || !this.instanceIsVisible(other)) continue
      other.updateMatrixWorld(true)
      otherBoxes.push(new THREE.Box3().setFromObject(other))
    }
    const best = findContactSnap(selectedBox, otherBoxes, maxDistance)
    if (!best) return false

    const worldPosition = selected.getWorldPosition(new THREE.Vector3())
    worldPosition[best.axis] += best.delta
    selected.position.copy(selected.parent?.worldToLocal(worldPosition) ?? worldPosition)
    selected.updateMatrix()
    selected.updateMatrixWorld(true)
    this.rememberAssemblyTransform(selected)
    this.updateAssemblySelectionVisual()
    this.notifyAssemblyTransform()
    return true
  }

  private instanceIsVisible(mesh: THREE.Object3D): boolean {
    let object: THREE.Object3D | null = mesh
    while (object) {
      if (!object.visible) return false
      object = object.parent
    }
    return true
  }

  setSymmetry(axis: 'off' | 'x' | 'y' | 'z'): void {
    this.symmetryAxis = axis
    this.updateSymmetryPlane()
  }

  private updateSymmetryPlane(): void {
    const axis = this.symmetryAxis
    if (axis === 'off' || this.entries.length === 0) {
      this.symPlane.visible = false
      return
    }
    const root = this.activePlateRoot()
    if (!root) {
      this.symPlane.visible = false
      return
    }
    const box = new THREE.Box3().setFromObject(root)
    if (box.isEmpty()) {
      this.symPlane.visible = false
      return
    }
    const center = box.getCenter(new THREE.Vector3())
    const size = box.getSize(new THREE.Vector3()).multiplyScalar(1.12)
    this.symPlane.position.copy(center)
    this.symPlane.rotation.set(0, 0, 0)
    if (axis === 'x') {
      this.symPlane.rotation.y = Math.PI / 2 // normal +X; plane spans world Z × Y
      this.symPlane.scale.set(size.z, size.y, 1)
    } else if (axis === 'y') {
      this.symPlane.rotation.x = Math.PI / 2 // normal -Y; plane spans world X × Z
      this.symPlane.scale.set(size.x, size.z, 1)
    } else {
      this.symPlane.scale.set(size.x, size.y, 1)
    }
    this.symPlane.visible = true
  }

  /**
   * Triangle -> mirrored-triangle lookup across the mesh's bounding-box
   * center plane. Built lazily per axis: each centroid is reflected and
   * snapped to the closest surface triangle within roughly one triangle's
   * size — asymmetric regions simply have no counterpart (-1).
   */
  private mirrorMapFor(entry: MeshEntry, axis: 'x' | 'y' | 'z'): Int32Array {
    let map = entry.mirrorMaps.get(axis)
    if (map) return map
    const comp = axis === 'x' ? 0 : axis === 'y' ? 1 : 2
    const planeCoord = entry.bboxCenter.getComponent(comp)
    map = new Int32Array(entry.triCount).fill(-1)
    const pos = entry.geometry.getAttribute('position').array as Float32Array
    const point = new THREE.Vector3()
    const res = { point: new THREE.Vector3(), distance: 0, faceIndex: 0 }
    for (let t = 0; t < entry.triCount; t++) {
      point.set(entry.centroids[t * 3], entry.centroids[t * 3 + 1], entry.centroids[t * 3 + 2])
      point.setComponent(comp, 2 * planeCoord - point.getComponent(comp))
      const o = t * 9
      const e1 = Math.hypot(pos[o] - pos[o + 3], pos[o + 1] - pos[o + 4], pos[o + 2] - pos[o + 5])
      const e2 = Math.hypot(pos[o + 3] - pos[o + 6], pos[o + 4] - pos[o + 7], pos[o + 5] - pos[o + 8])
      const e3 = Math.hypot(pos[o + 6] - pos[o], pos[o + 7] - pos[o + 1], pos[o + 8] - pos[o + 2])
      const tolerance = (e1 + e2 + e3) / 3
      const hit = entry.bvh.closestPointToPoint(point, res, 0, tolerance)
      if (hit) map[t] = hit.faceIndex
    }
    entry.mirrorMaps.set(axis, map)
    return map
  }

  /**
   * Per-triangle ambient occlusion: cosine-weighted hemisphere of rays from
   * each centroid against the mesh's own BVH; any hit blocks that direction.
   * Values are relative — crevice selection uses per-mesh quantiles, not
   * absolute cutoffs, because open geometry rarely exceeds ~0.5.
   */
  private aoFor(entry: MeshEntry): Float32Array {
    if (entry.ao) return entry.ao
    const RAYS = 16
    const GOLDEN = 2.399963229728653
    const dirs = new Float32Array(RAYS * 3)
    for (let i = 0; i < RAYS; i++) {
      const u = (i + 0.5) / RAYS
      const r = Math.sqrt(u)
      dirs[i * 3] = r * Math.cos(i * GOLDEN)
      dirs[i * 3 + 1] = r * Math.sin(i * GOLDEN)
      dirs[i * 3 + 2] = Math.sqrt(1 - u)
    }
    const size = entry.geometry.boundingBox!.getSize(new THREE.Vector3())
    const eps = Math.max(size.x, size.y, size.z) * 2.5e-4
    const ao = new Float32Array(entry.triCount)
    const ray = new THREE.Ray()
    const n = new THREE.Vector3()
    const tan = new THREE.Vector3()
    const bitan = new THREE.Vector3()
    const fn = entry.faceNormals
    const cen = entry.centroids
    for (let t = 0; t < entry.triCount; t++) {
      n.set(fn[t * 3], fn[t * 3 + 1], fn[t * 3 + 2])
      tan.set(1, 0, 0)
      if (Math.abs(n.x) > 0.9) tan.set(0, 1, 0)
      tan.cross(n).normalize()
      bitan.crossVectors(n, tan)
      let hits = 0
      for (let i = 0; i < RAYS; i++) {
        const dx = dirs[i * 3]
        const dy = dirs[i * 3 + 1]
        const dz = dirs[i * 3 + 2]
        ray.direction
          .set(
            tan.x * dx + bitan.x * dy + n.x * dz,
            tan.y * dx + bitan.y * dy + n.y * dz,
            tan.z * dx + bitan.z * dy + n.z * dz
          )
        ray.origin.set(cen[t * 3], cen[t * 3 + 1], cen[t * 3 + 2]).addScaledVector(n, eps)
        if (entry.bvh.raycastFirst(ray, THREE.DoubleSide)) hits++
      }
      ao[t] = hits / RAYS
    }
    entry.ao = ao
    entry.aoSorted = Float32Array.from(ao).sort()
    return ao
  }

  /** Per-triangle sharpest crease: max angle between its normal and each neighbor's. */
  private edgeAngleFor(entry: MeshEntry): Float32Array {
    if (entry.edgeAngle) return entry.edgeAngle
    const angles = new Float32Array(entry.triCount)
    const fn = entry.faceNormals
    for (let t = 0; t < entry.triCount; t++) {
      let maxDeg = 0
      for (let e = 0; e < 3; e++) {
        const nb = entry.adjacency[t * 3 + e]
        if (nb < 0) continue
        const dot = Math.min(
          1,
          Math.max(
            -1,
            fn[t * 3] * fn[nb * 3] + fn[t * 3 + 1] * fn[nb * 3 + 1] + fn[t * 3 + 2] * fn[nb * 3 + 2]
          )
        )
        const deg = (Math.acos(dot) * 180) / Math.PI
        if (deg > maxDeg) maxDeg = deg
      }
      angles[t] = maxDeg
    }
    entry.edgeAngle = angles
    return angles
  }

  /**
   * Smart selection across all meshes. crevice: `value` is target coverage
   * (0..1 fraction of the surface) — the most-occluded triangles up to that
   * share, per mesh, never below an absolute AO floor. edge: `value` is the
   * minimum crease angle in degrees. Metric arrays are computed on first
   * use and cached until the document changes.
   */
  /** Whether AO has been computed for every mesh (i.e. crevice select is instant). */
  hasAo(): boolean {
    return this.entries.length > 0 && this.entries.every((entry) => entry.ao !== undefined)
  }

  /** No triangle this open ever counts as crevice, whatever the coverage asks. */
  private static readonly AO_FLOOR = 0.08

  smartSelect(kind: SmartKind, value: number): { meshIndex: number; tris: number[] }[] {
    const out: { meshIndex: number; tris: number[] }[] = []
    for (const entry of this.entries) {
      if (!entry.instances.some((mesh) => this.instanceIsVisible(mesh))) continue
      const metric = kind === 'crevice' ? this.aoFor(entry) : this.edgeAngleFor(entry)
      let cutoff = value
      if (kind === 'crevice') {
        const sorted = entry.aoSorted!
        const q = sorted[Math.min(sorted.length - 1, Math.floor((1 - value) * sorted.length))]
        cutoff = Math.max(q, Viewer.AO_FLOOR)
      }
      const tris: number[] = []
      for (let t = 0; t < entry.triCount; t++) {
        if (metric[t] >= cutoff) tris.push(t)
      }
      if (tris.length > 0) out.push({ meshIndex: entry.meshIndex, tris })
    }
    return out
  }

  /** Find same-color islands below threshold and their strongest neighboring color. */
  gapFill(thresholdMm2: number): GapPatch[] {
    if (thresholdMm2 <= 0) return []
    const settings = this.hooks.settings()
    const out: GapPatch[] = []
    for (const entry of this.entries) {
      const eligible = entry.instances.some((mesh) => {
        const instanceIndex = (mesh.userData as { instanceIndex: number }).instanceIndex
        return (
          this.instanceIsVisible(mesh) &&
          !settings.paintLockedInstances.includes(instanceIndex) &&
          (settings.activeInstance === 'all' || settings.activeInstance === instanceIndex)
        )
      })
      if (!eligible) continue

      const positions = entry.geometry.getAttribute('position').array as Float32Array
      const visited = new Uint8Array(entry.triCount)
      for (let seed = 0; seed < entry.triCount; seed++) {
        if (visited[seed]) continue
        const key = this.hooks.paintKey(entry.meshIndex, seed)
        const tris: number[] = []
        const queue = [seed]
        const neighborWeights = new Map<string, { length: number; tri: number }>()
        visited[seed] = 1
        let area = 0

        while (queue.length > 0) {
          const t = queue.pop()!
          tris.push(t)
          const o = t * 9
          const abx = positions[o + 3] - positions[o]
          const aby = positions[o + 4] - positions[o + 1]
          const abz = positions[o + 5] - positions[o + 2]
          const acx = positions[o + 6] - positions[o]
          const acy = positions[o + 7] - positions[o + 1]
          const acz = positions[o + 8] - positions[o + 2]
          area +=
            Math.hypot(
              aby * acz - abz * acy,
              abz * acx - abx * acz,
              abx * acy - aby * acx
            ) * 0.5

          for (let edge = 0; edge < 3; edge++) {
            const neighbor = entry.adjacency[t * 3 + edge]
            if (neighbor < 0) continue
            const neighborKey = this.hooks.paintKey(entry.meshIndex, neighbor)
            if (neighborKey === key) {
              if (!visited[neighbor]) {
                visited[neighbor] = 1
                queue.push(neighbor)
              }
              continue
            }
            const a = o + edge * 3
            const b = o + ((edge + 1) % 3) * 3
            const length = Math.hypot(
              positions[b] - positions[a],
              positions[b + 1] - positions[a + 1],
              positions[b + 2] - positions[a + 2]
            )
            const candidate = neighborWeights.get(neighborKey)
            if (candidate) candidate.length += length
            else neighborWeights.set(neighborKey, { length, tri: neighbor })
          }
        }

        if (area >= thresholdMm2 || neighborWeights.size === 0) continue
        let best: { length: number; tri: number } | null = null
        for (const candidate of neighborWeights.values()) {
          if (!best || candidate.length > best.length) best = candidate
        }
        if (best) out.push({ meshIndex: entry.meshIndex, tris, neighborTri: best.tri })
      }
    }
    return out
  }

  fitView(): void {
    const root = this.activePlateRoot()
    if (!root) return
    if (this.cameraNavigation.fit(root)) this.addFramingMargin(this.framingMargin(this.viewportWidth))
  }

  private framingMargin(width: number): number {
    // Leave room for the filament rail and, on phones, the bottom tools.
    return width <= 720 ? 1.45 : 1.1
  }

  private addFramingMargin(scale: number): void {
    this.camera.position.sub(this.controls.target).multiplyScalar(scale).add(this.controls.target)
    this.controls.update()
  }

  setViewOrientation(orientation: ViewOrientation): void {
    this.setViewDirection(viewOrientationVector(orientation))
  }

  setViewDirection(view: ViewDirection): void {
    this.cameraNavigation.setDirection(view)
  }

  orbitFromCompass(azimuth: number, elevation: number): void {
    this.cameraNavigation.orbitByAngles(azimuth, elevation)
  }

  private emitCameraView(): void {
    const next = this.cameraNavigation.frame()
    const previous = this.lastCameraView
    if (
      previous &&
      next.direction.every((value, index) => Math.abs(value - previous.direction[index]) < 1e-5) &&
      next.up.every((value, index) => Math.abs(value - previous.up[index]) < 1e-5)
    ) return
    this.lastCameraView = next
    this.hooks.onCameraView(next)
  }

  private rgbFor(hex: string): [number, number, number] {
    let rgb = this.colorCache.get(hex)
    if (!rgb) {
      const c = new THREE.Color()
      c.setStyle(hex)
      rgb = [c.r, c.g, c.b]
      this.colorCache.set(hex, rgb)
    }
    return rgb
  }

  private sourceTriangle(entry: MeshEntry, tri: number): AdaptiveTriangle {
    const positions = entry.geometry.getAttribute('position').array as Float32Array
    const point = (vertex: number): AdaptivePoint => {
      const offset = tri * 9 + vertex * 3
      return { x: positions[offset], y: positions[offset + 1], z: positions[offset + 2] }
    }
    return [point(0), point(1), point(2)]
  }

  refreshAllColors(colorFor: (meshIndex: number, tri: number) => string): void {
    this.clearFillPreview()
    for (const entry of this.entries) {
      const arr = entry.colorAttr.array as Float32Array
      for (let t = 0; t < entry.triCount; t++) {
        const [r, g, b] = this.rgbFor(colorFor(entry.meshIndex, t))
        for (let v = 0; v < 3; v++) {
          arr[t * 9 + v * 3] = r
          arr[t * 9 + v * 3 + 1] = g
          arr[t * 9 + v * 3 + 2] = b
        }
      }
      entry.colorAttr.needsUpdate = true
    }
    this.adaptiveRenderer.refreshColors()
  }

  setTrianglesColor(meshIndex: number, tris: number[], _hex: string): void {
    this.clearFillPreview()
    const entry = this.entries[meshIndex]
    if (!entry || tris.length === 0) return
    const arr = entry.colorAttr.array as Float32Array
    let min = Infinity
    let max = -Infinity
    for (const t of tris) {
      const state = this.hooks.paintState(meshIndex, t)
      const [r, g, b] = this.rgbFor(this.hooks.colorForState(state))
      for (let v = 0; v < 3; v++) {
        arr[t * 9 + v * 3] = r
        arr[t * 9 + v * 3 + 1] = g
        arr[t * 9 + v * 3 + 2] = b
      }
      if (t < min) min = t
      if (t > max) max = t
    }
    entry.colorAttr.addUpdateRange(min * 9, (max - min + 1) * 9)
    entry.colorAttr.needsUpdate = true
    this.adaptiveRenderer.syncTriangles(meshIndex, tris)
  }

  // ---------------------------------------------------------------- painting

  private shouldPaint(e: PointerEvent): boolean {
    if (this.entries.length === 0 || this.strokeEnding) return false
    const settings = this.hooks.settings()
    if (settings.tool === 'gap') return false
    if (e.pointerType === 'pen') return true
    // Holding cmd (or ctrl) temporarily orbits even in paint mode.
    return settings.mode === 'paint' && e.button === 0 && !e.altKey && !e.metaKey && !e.ctrlKey
  }

  private appendPointerSamples(
    target: { x: number; y: number; pressure: number }[],
    e: PointerEvent
  ): void {
    const append = (sample: PointerEvent): void => {
      const last = target[target.length - 1]
      const next = { x: sample.clientX, y: sample.clientY, pressure: sample.pressure }
      if (last && last.x === sample.clientX && last.y === sample.clientY) {
        last.pressure = sample.pressure
        return
      }
      // Coalesced Pencil events often differ by sub-pixels. Keep latest point
      // inside each 4px run; flushPaint interpolates continuous coverage.
      const previous = target[target.length - 2]
      if (last && (!previous || Math.hypot(next.x - previous.x, next.y - previous.y) < 4)) {
        target[target.length - 1] = next
      } else {
        target.push(next)
      }
    }
    for (const sample of e.getCoalescedEvents?.() ?? []) append(sample)
    append(e)

    if (target.length <= MAX_PENDING_PAINT_POINTS) return
    const compacted: { x: number; y: number; pressure: number }[] = []
    const lastIndex = target.length - 1
    for (let i = 0; i < MAX_PENDING_PAINT_POINTS; i++) {
      compacted.push(target[Math.round((i * lastIndex) / (MAX_PENDING_PAINT_POINTS - 1))])
    }
    target.splice(0, target.length, ...compacted)
  }

  private appendLassoSamples(e: PointerEvent): void {
    for (const sample of e.getCoalescedEvents?.() ?? []) {
      this.addLassoPoint(sample.clientX, sample.clientY)
    }
    this.addLassoPoint(e.clientX, e.clientY)
  }

  private beginStroke(e: PointerEvent): void {
    const settings = this.hooks.settings()
    this.colorInsideLinesStroke.clear()
    this.canvasRect = this.canvas.getBoundingClientRect()
    // The eyedropper samples and stops — no stroke, so no history entry.
    if (settings.tool === 'picker') {
      this.pickAt(e.clientX, e.clientY, settings)
      return
    }
    this.strokeActive = true
    this.strokeEnding = false
    this.strokePointerId = e.pointerId
    this.strokePointerType = e.pointerType
    this.pendingPaint.length = 0
    this.paintQueue.length = 0
    this.strokePressure = e.pressure
    this.strokeAnchorPt = { x: e.clientX, y: e.clientY }
    if (settings.tool === 'lasso') {
      // Paint hooks fire once, on release, from the closed loop.
      this.lassoPoints = [{ x: e.clientX, y: e.clientY }]
      return
    }
    this.lastQueuedPaintPt = { x: e.clientX, y: e.clientY, pressure: e.pressure }
    this.hooks.onStrokeStart()
    this.paintAtClient(e.clientX, e.clientY)
  }

  private pickAt(clientX: number, clientY: number, settings: ViewerSettings): void {
    const hit = this.raycastAt(clientX, clientY, settings)
    if (!hit) return
    const mesh = hit.object as THREE.Mesh
    const { meshIndex } = mesh.userData as { meshIndex: number }
    const tri = hit.faceIndex!
    const state = this.hooks.paintState(meshIndex, tri)
    let adaptiveSlot: number | undefined
    if (state?.kind === 'adaptive') {
      mesh.updateMatrixWorld()
      const local = hit.point.clone().applyMatrix4(new THREE.Matrix4().copy(mesh.matrixWorld).invert())
      adaptiveSlot =
        adaptiveSlotAtPoint(state.tree, this.sourceTriangle(this.entries[meshIndex], tri), local) ?? undefined
    }
    this.hooks.onPickColor(meshIndex, tri, adaptiveSlot)
  }

  private addLassoPoint(x: number, y: number): void {
    const points = this.lassoPoints
    if (!points) return
    const last = points[points.length - 1]
    if (Math.hypot(x - last.x, y - last.y) < 3) return
    points.push({ x, y })
  }

  /** Drops the in-progress loop without painting (cancel / camera takeover). */
  private cancelLasso(): void {
    this.colorInsideLinesStroke.clear()
    this.lassoPoints = null
    this.clearLassoOverlay()
    this.strokeActive = false
    this.strokeEnding = false
    this.strokePointerId = -1
    this.strokePointerType = ''
    this.pendingPaint.length = 0
    this.paintQueue.length = 0
    this.lastQueuedPaintPt = null
    this.strokeAnchorPt = null
  }

  private clearLassoOverlay(): void {
    this.lassoCtx?.clearRect(0, 0, this.canvasRect.width, this.canvasRect.height)
  }

  private drawLasso(): void {
    const ctx = this.lassoCtx
    const points = this.lassoPoints
    if (!ctx || !points) return
    const rect = this.canvasRect
    ctx.clearRect(0, 0, rect.width, rect.height)
    if (points.length < 2) return
    ctx.beginPath()
    ctx.moveTo(points[0].x - rect.left, points[0].y - rect.top)
    for (let i = 1; i < points.length; i++) ctx.lineTo(points[i].x - rect.left, points[i].y - rect.top)
    ctx.closePath()
    ctx.fillStyle = 'rgba(255, 255, 255, 0.08)'
    ctx.fill()
    ctx.setLineDash([6, 4])
    ctx.lineWidth = 1.5
    ctx.strokeStyle = 'rgba(255, 255, 255, 0.95)'
    ctx.stroke()
  }

  /**
   * Selects every triangle whose centroid projects inside the loop, faces the
   * camera and is the first thing the camera sees along that direction, then
   * commits the whole selection as one stroke.
   */
  private commitLasso(points: { x: number; y: number }[]): void {
    if (points.length < 3 || this.entries.length === 0) return
    const settings = this.hooks.settings()
    const rect = this.canvasRect

    const paintTargets: THREE.Mesh[] = []
    const surfaceTargets: THREE.Mesh[] = []
    for (const entry of this.entries) {
      for (const mesh of entry.instances) {
        const idx = (mesh.userData as { instanceIndex: number }).instanceIndex
        if (!this.instanceIsVisible(mesh)) continue
        if (instanceParticipatesInFocusedPaint(idx, settings.activeInstance)) {
          surfaceTargets.push(mesh)
        }
        if (
          !settings.paintLockedInstances.includes(idx) &&
          instanceParticipatesInFocusedPaint(idx, settings.activeInstance)
        ) paintTargets.push(mesh)
      }
    }
    if (paintTargets.length === 0) return

    const camPos = this.camera.position
    const world = new THREE.Vector3()
    const ndc = new THREE.Vector3()
    const normal = new THREE.Vector3()
    const toCam = new THREE.Vector3()
    const dir = new THREE.Vector3()
    const hits = new Map<number, Set<number>>()

    for (const mesh of paintTargets) {
      const { meshIndex } = mesh.userData as { meshIndex: number }
      const entry = this.entries[meshIndex]
      mesh.updateMatrixWorld()
      const mw = mesh.matrixWorld
      const nm = new THREE.Matrix3().getNormalMatrix(mw)
      for (let t = 0; t < entry.triCount; t++) {
        world.fromArray(entry.centroids, t * 3).applyMatrix4(mw)
        ndc.copy(world).project(this.camera)
        if (ndc.z > 1) continue // behind the camera
        normal.fromArray(entry.faceNormals, t * 3).applyMatrix3(nm)
        toCam.copy(camPos).sub(world)
        if (normal.dot(toCam) <= 0) continue // back-facing
        const sx = rect.left + (ndc.x * 0.5 + 0.5) * rect.width
        const sy = rect.top + (-ndc.y * 0.5 + 0.5) * rect.height
        if (!pointInPolygon(sx, sy, points)) continue
        const distance = toCam.length()
        dir.copy(world).sub(camPos).divideScalar(Math.max(distance, 1e-6))
        this.raycaster.set(camPos, dir)
        this.raycaster.firstHitOnly = !this.sectionEnabled
        const intersections = this.raycaster.intersectObjects(surfaceTargets, false)
        const first = this.sectionEnabled
          ? intersections.find((candidate) => this.sectionPlane.distanceToPoint(candidate.point) >= -1e-5)
          : intersections[0]
        if (!first) continue
        const isSelf = first.object === mesh && first.faceIndex === t
        if (!isSelf && Math.abs(first.distance - distance) > 1e-3 * distance) continue
        let set = hits.get(meshIndex)
        if (!set) {
          set = new Set()
          hits.set(meshIndex, set)
        }
        set.add(t)
      }
    }
    if (hits.size === 0) return

    if (settings.symmetry !== 'off') {
      for (const [meshIndex, set] of hits) {
        const map = this.mirrorMapFor(this.entries[meshIndex], settings.symmetry)
        for (const t of [...set]) {
          const m = map[t]
          if (m >= 0) set.add(m)
        }
      }
    }

    this.hooks.onStrokeStart()
    for (const [meshIndex, set] of hits) this.hooks.onPaintTriangles(meshIndex, Array.from(set))
    this.hooks.onStrokeEnd()
  }

  private onPointerDown = (e: PointerEvent) => {
    const mode = this.hooks.settings().mode
    const assemblyMode = mode === 'assemble'
    if (touchCameraMode({ pointerType: e.pointerType, mode })) {
      this.onTouchDown(e)
      return
    }
    const cameraMode = pointerCameraMode({
      pointerType: e.pointerType,
      button: e.button,
      altKey: e.altKey,
      metaKey: e.metaKey,
      ctrlKey: e.ctrlKey,
      spaceKey: this.spacePanPressed,
    })
    if (cameraMode && !this.transformControls.dragging) {
      this.startPointerCameraGesture(e, cameraMode)
      return
    }
    if (assemblyMode) {
      // Gizmo owns its handles. Parts select. Empty-space trackpad drag falls
      // through to OrbitControls so assembly never traps camera rotation.
      const overTransformControl = Boolean(
        this.transformControls.dragging || this.transformControls.axis
      )
      const orbitModifier = e.altKey
      const hit = !overTransformControl && !orbitModifier && e.button === 0
        ? this.assemblyRaycastAt(e.clientX, e.clientY)
        : null
      if (hit && this.assemblyPlaceOnFace) {
        e.preventDefault()
        e.stopImmediatePropagation()
        this.placeAssemblyHitOnFace(hit)
        return
      }
      if (hit && this.assemblyPhysics && this.startPhysicsGrab(hit, e)) {
        e.preventDefault()
        e.stopImmediatePropagation()
        return
      }
      const intent = assemblyPointerIntent({
        button: e.button,
        overTransformControl,
        hitPart: Boolean(hit),
        orbitModifier,
      })
      if (intent === 'transform') return
      if (intent === 'camera') return
      e.preventDefault()
      e.stopImmediatePropagation()
      const hitInstance = hit
        ? ((hit.object.userData as { instanceIndex: number }).instanceIndex ?? null)
        : null
      this.selectAssemblyMesh(hitInstance === null ? null : this.assemblyHandles.get(hitInstance) ?? null)
      return
    }
    if (
      mode === 'orbit' &&
      e.button === 0 &&
      (e.pointerType === 'mouse' || e.pointerType === 'pen')
    ) {
      this.objectSelectTap = {
        pointerId: e.pointerId,
        x: e.clientX,
        y: e.clientY,
        t: performance.now(),
      }
    }
    if (this.strokeActive) return
    const settings = this.hooks.settings()
    const plainMousePrimary =
      e.pointerType === 'mouse' && e.button === 0 && !e.altKey && !e.metaKey && !e.ctrlKey
    // Paint starts on geometry. Empty-canvas primary drag rotates immediately,
    // so camera movement never requires switching to Hand.
    if (plainMousePrimary && settings.mode === 'paint' && !this.raycastAt(e.clientX, e.clientY, settings)) {
      this.startPointerCameraGesture(e, 'rotate')
      return
    }
    if (!this.shouldPaint(e)) return

    e.preventDefault()
    e.stopImmediatePropagation()
    try {
      this.canvas.setPointerCapture(e.pointerId)
    } catch {
      // synthetic or already-released pointers can't be captured — paint anyway
    }
    this.beginStroke(e)
  }

  private startCameraGesture(): void {
    if (this.cameraGesture) return
    this.cameraGesture = true
    this.pendingHover = null
    this.hideBrushCursor()
    this.hideHoverIndicator()
    this.setOrbitActive(true)
  }

  private stopCameraGesture(): void {
    if (!this.cameraGesture) return
    this.cameraGesture = false
    this.setOrbitActive(false)
  }

  private startPointerCameraGesture(e: PointerEvent, mode: PointerCameraMode): void {
    e.preventDefault()
    e.stopImmediatePropagation()
    try {
      this.canvas.setPointerCapture(e.pointerId)
    } catch {
      // Synthetic pointers may not support capture.
    }
    this.pointerCameraGesture = {
      pointerId: e.pointerId,
      mode,
      x: e.clientX,
      y: e.clientY,
    }
    this.canvas.classList.toggle('space-pan-active', mode === 'pan' && this.spacePanPressed)
    this.cameraNavigation.clearMomentum()
    this.startCameraGesture()
  }

  private movePointerCameraGesture(e: PointerEvent): void {
    const gesture = this.pointerCameraGesture
    if (!gesture || gesture.pointerId !== e.pointerId) return
    const dx = e.clientX - gesture.x
    const dy = e.clientY - gesture.y
    if (gesture.mode === 'rotate') {
      this.cameraNavigation.rotateDrag(dx, dy, this.canvasRect.height, performance.now())
    } else {
      this.cameraNavigation.panDrag(dx, dy, this.canvasRect.height)
    }
    gesture.x = e.clientX
    gesture.y = e.clientY
  }

  /** Fingers always steer camera. Apple Pencil owns paint and part dragging. */
  private onTouchDown(e: PointerEvent): void {
    // Palm rejection: fingers landing while the Pencil is drawing are inert.
    if (this.strokeActive && this.strokePointerType === 'pen') {
      e.preventDefault()
      e.stopImmediatePropagation()
      return
    }
    if (this.physicsGrab) {
      e.preventDefault()
      e.stopImmediatePropagation()
      return
    }
    this.activeTouches.add(e.pointerId)
    this.touchPoints.set(e.pointerId, { x: e.clientX, y: e.clientY })
    this.tapDown.set(e.pointerId, { x: e.clientX, y: e.clientY, t: performance.now() })
    if (this.touchPoints.size >= 2) {
      // Multitouch releases must never count toward double-tap-to-fit.
      this.tapDown.clear()
      this.lastTap = null
    }
    e.preventDefault()
    e.stopImmediatePropagation()
    try {
      this.canvas.setPointerCapture(e.pointerId)
    } catch {
      // synthetic pointers can't be captured
    }
    this.cameraNavigation.clearMomentum()

    if (!this.cameraGesture) this.startCameraGesture()
  }

  private onPointerMove = (e: PointerEvent) => {
    const selectTap = this.objectSelectTap
    if (
      selectTap?.pointerId === e.pointerId &&
      Math.hypot(e.clientX - selectTap.x, e.clientY - selectTap.y) > 7
    ) {
      this.objectSelectTap = null
    }
    this.updateBrushCursor(e)
    const pointerMode = this.hooks.settings().mode
    if (
      pointerMode === 'orbit' &&
      e.buttons === 0 &&
      (e.pointerType === 'mouse' || e.pointerType === 'pen') &&
      !e.altKey &&
      !e.metaKey &&
      !e.ctrlKey &&
      !this.spacePanPressed
    ) {
      this.pendingObjectHover = { x: e.clientX, y: e.clientY }
    } else if (this.objectHoverOutline.visible) {
      this.hideObjectHover()
    }
    if (this.pointerCameraGesture?.pointerId === e.pointerId) {
      e.preventDefault()
      e.stopImmediatePropagation()
      this.movePointerCameraGesture(e)
      return
    }
    if (this.physicsGrab && e.pointerId === this.physicsGrab.pointerId) {
      e.preventDefault()
      e.stopImmediatePropagation()
      this.movePhysicsTarget(e)
      return
    }
    if (e.pointerType === 'touch') {
      if (this.cameraGesture) {
        e.preventDefault()
        e.stopImmediatePropagation()
        this.cameraMove(e)
        return
      }
      // Keep positions fresh if camera gesture was interrupted externally.
      const pt = this.touchPoints.get(e.pointerId)
      if (pt && !this.strokeActive) {
        pt.x = e.clientX
        pt.y = e.clientY
      }
    }
    // Pencil hover (iPadOS fires pen moves while the tip floats near the
    // screen) and mouse hover both project the surface cursor.
    if (!this.strokeActive && this.entries.length > 0) {
      const settings = this.hooks.settings()
      if (settings.mode === 'assemble' && this.assemblyPlaceOnFace) {
        this.updatePlaceOnFaceIndicator(e.clientX, e.clientY)
        return
      }
      const hovering =
        settings.mode === 'paint' &&
        (e.pointerType === 'pen' ||
        (e.pointerType === 'mouse' && settings.mode === 'paint' && !e.altKey && !e.metaKey && !e.ctrlKey)
        )
      if (hovering) {
        this.lastHoverPosition = { x: e.clientX, y: e.clientY }
        this.pendingHover = { ...this.lastHoverPosition }
      } else {
        this.lastHoverPosition = null
        this.pendingHover = null
        this.hideHoverIndicator()
      }
    }
    if (!this.strokeActive || e.pointerId !== this.strokePointerId) return
    e.preventDefault()
    e.stopImmediatePropagation()
    if (this.lassoPoints) {
      this.appendLassoSamples(e)
      return
    }
    const settings = this.hooks.settings()
    // Queue for the next frame; painting per pointer event (Pencil delivers
    // up to 240/s) is what made strokes lag.
    if (settings.tool !== 'fill' && settings.tool !== 'region') {
      this.appendPointerSamples(this.pendingPaint, e)
    }
  }

  /**
   * One finger orbits; two fingers pan, pinch-zoom and twist-spin in a
   * single continuous gesture. All math is incremental per move event.
   */
  private cameraMove(e: PointerEvent): void {
    const pt = this.touchPoints.get(e.pointerId)
    if (!pt) return
    let pointerRank = 0
    let rank = 0
    let other: { x: number; y: number } | null = null
    for (const [id, candidate] of this.touchPoints) {
      if (id === e.pointerId) pointerRank = rank
      else if (rank < 2 && other === null) other = candidate
      rank++
    }
    if (pointerRank > 1) {
      // Third-plus fingers ride along without steering.
      pt.x = e.clientX
      pt.y = e.clientY
      return
    }
    if (this.touchPoints.size === 1) {
      const dx = e.clientX - pt.x
      const dy = e.clientY - pt.y
      this.cameraNavigation.rotateDrag(dx, dy, this.canvasRect.height, performance.now())
    } else if (other) {
      const prevDist = Math.hypot(pt.x - other.x, pt.y - other.y)
      const currDist = Math.hypot(e.clientX - other.x, e.clientY - other.y)
      const a0 = Math.atan2(pt.y - other.y, pt.x - other.x)
      const a1 = Math.atan2(e.clientY - other.y, e.clientX - other.x)
      let twist = a1 - a0
      if (twist > Math.PI) twist -= 2 * Math.PI
      if (twist < -Math.PI) twist += 2 * Math.PI
      this.cameraNavigation.transformTouch(
        (e.clientX - pt.x) / 2,
        (e.clientY - pt.y) / 2,
        prevDist > 24 && currDist > 24 ? prevDist / currDist : 1,
        twist,
        this.canvasRect.height
      )
    }
    pt.x = e.clientX
    pt.y = e.clientY
  }

  private onPointerUp = (e: PointerEvent) => {
    const canceled = e.type === 'pointercancel'
    const selectTap = this.objectSelectTap
    if (selectTap?.pointerId === e.pointerId) {
      this.objectSelectTap = null
      if (isObjectSelectionTap({
        downX: selectTap.x,
        downY: selectTap.y,
        downTime: selectTap.t,
        upX: e.clientX,
        upY: e.clientY,
        upTime: performance.now(),
        canceled,
      })) {
        this.selectObjectAt(e.clientX, e.clientY)
      }
    }
    if (this.pointerCameraGesture?.pointerId === e.pointerId) {
      e.preventDefault()
      e.stopImmediatePropagation()
      if (this.canvas.hasPointerCapture(e.pointerId)) this.canvas.releasePointerCapture(e.pointerId)
      this.pointerCameraGesture = null
      this.canvas.classList.remove('space-pan-active')
      this.stopCameraGesture()
      this.cameraNavigation.endGesture(canceled, performance.now())
      return
    }
    if (this.physicsGrab && e.pointerId === this.physicsGrab.pointerId) {
      e.preventDefault()
      e.stopImmediatePropagation()
      if (this.canvas.hasPointerCapture(e.pointerId)) this.canvas.releasePointerCapture(e.pointerId)
      this.finishPhysicsGrab(true, !e.shiftKey && !canceled)
      return
    }
    if (e.pointerType === 'touch') {
      this.activeTouches.delete(e.pointerId)
      this.touchPoints.delete(e.pointerId)
      if (this.cameraGesture) {
        e.preventDefault()
        e.stopImmediatePropagation()
        if (this.canvas.hasPointerCapture(e.pointerId)) this.canvas.releasePointerCapture(e.pointerId)
        if (this.touchPoints.size === 0) {
          this.stopCameraGesture()
          this.cameraNavigation.endGesture(canceled, performance.now())
        }
        if (canceled) {
          this.tapDown.delete(e.pointerId)
          this.lastTap = null
        } else {
          this.handleTouchTap(e)
        }
        return
      }
      if (canceled) {
        this.tapDown.delete(e.pointerId)
        this.lastTap = null
      } else {
        this.handleTouchTap(e)
      }
    }

    if (!this.strokeActive || e.pointerId !== this.strokePointerId) return
    e.preventDefault()
    e.stopImmediatePropagation()
    if (this.canvas.hasPointerCapture(e.pointerId)) this.canvas.releasePointerCapture(e.pointerId)
    if (canceled && this.lassoPoints) {
      this.cancelLasso()
      return
    }
    this.endStroke()
  }

  /** Finger tap selects assembly part; double-tap fits from every mode. */
  private handleTouchTap(e: PointerEvent): void {
    const down = this.tapDown.get(e.pointerId)
    this.tapDown.delete(e.pointerId)
    if (!down || this.strokeActive || this.activeTouches.size > 0) return
    const now = performance.now()
    const quickTap = now - down.t < 250 && Math.hypot(e.clientX - down.x, e.clientY - down.y) < 12
    if (!quickTap) {
      this.lastTap = null
      return
    }
    if (
      this.lastTap &&
      now - this.lastTap.t < 350 &&
      Math.hypot(e.clientX - this.lastTap.x, e.clientY - this.lastTap.y) < 60
    ) {
      this.lastTap = null
      this.fitView()
      return
    }
    this.lastTap = { x: e.clientX, y: e.clientY, t: now }

    const mode = this.hooks.settings().mode
    if (mode === 'orbit') {
      this.selectObjectAt(e.clientX, e.clientY)
      return
    }
    if (mode !== 'assemble') return
    const hit = this.assemblyRaycastAt(e.clientX, e.clientY)
    if (hit && this.assemblyPlaceOnFace) {
      this.lastTap = null
      this.placeAssemblyHitOnFace(hit)
      return
    }
    const hitInstance = hit
      ? ((hit.object.userData as { instanceIndex: number }).instanceIndex ?? null)
      : null
    this.selectAssemblyMesh(hitInstance === null ? null : this.assemblyHandles.get(hitInstance) ?? null)
  }

  private endStroke(): void {
    if (!this.strokeActive) return
    const lasso = this.lassoPoints
    if (!lasso) {
      this.enqueuePendingPaint()
      this.strokeEnding = true
      this.strokePointerId = -1
      if (this.paintQueue.length > 0) return
    }
    this.finishStroke(lasso)
  }

  private finishStroke(lasso: { x: number; y: number }[] | null): void {
    this.colorInsideLinesStroke.clear()
    this.strokeActive = false
    this.strokeEnding = false
    this.strokePointerId = -1
    this.strokePointerType = ''
    this.pendingPaint.length = 0
    this.paintQueue.length = 0
    this.lastQueuedPaintPt = null
    this.strokeAnchorPt = null
    if (lasso) {
      this.lassoPoints = null
      this.clearLassoOverlay()
      this.commitLasso(lasso)
      return
    }
    this.hooks.onStrokeEnd()
  }

  /**
   * Convert raw pointer points to continuous circle stamps. Conversion is
   * cheap; execution stays queued and time-budgeted by flushPaint.
   */
  private enqueuePendingPaint(): void {
    if (!this.strokeActive || this.pendingPaint.length === 0) return
    for (const target of this.pendingPaint) {
      const locked = this.lockStrokePoint(target.x, target.y)
      const next = { x: locked.x, y: locked.y, pressure: target.pressure }
      const last = this.lastQueuedPaintPt ?? next
      const spacing = Math.max(4, this.cursorRadiusPx(this.hooks.settings()) * 0.5)
      enqueuePaintSegment(this.paintQueue, last, next, spacing, MAX_SEGMENT_STAMPS)
      this.lastQueuedPaintPt = next
    }
    this.pendingPaint.length = 0
  }

  /** Run at most one expensive dense-mesh stamp, or two cheap stamps, per frame. */
  private flushPaint(): void {
    if (!this.strokeActive) return
    this.enqueuePendingPaint()
    if (this.paintQueue.length > 0) {
      drainPaintFrame(this.paintQueue, (sample) => {
        this.strokePressure = sample.pressure
        this.paintAtClient(sample.x, sample.y)
      })
    }
    if (this.strokeEnding && this.paintQueue.length === 0 && this.pendingPaint.length === 0) {
      this.finishStroke(null)
    }
  }

  private lockStrokePoint(x: number, y: number): { x: number; y: number } {
    const anchor = this.strokeAnchorPt
    if (!anchor) return { x, y }
    const lock = this.hooks.settings().strokeLock
    if (lock === 'vertical') return { x: anchor.x, y }
    if (lock === 'horizontal') return { x, y: anchor.y }
    return { x, y }
  }

  private raycastAt(clientX: number, clientY: number, settings: ViewerSettings): THREE.Intersection | null {
    const rect = this.canvasRect
    const ndc = this.rayNdc.set(
      ((clientX - rect.left) / rect.width) * 2 - 1,
      -((clientY - rect.top) / rect.height) * 2 + 1
    )
    this.raycaster.setFromCamera(ndc, this.camera)

    const targets = this.rayTargets
    targets.length = 0
    for (const entry of this.entries) {
      for (const mesh of entry.instances) {
        const instanceIndex = (mesh.userData as { instanceIndex: number }).instanceIndex
        if (
          this.instanceIsVisible(mesh) &&
          instanceParticipatesInFocusedPaint(instanceIndex, settings.activeInstance)
        ) targets.push(mesh)
      }
    }
    if (targets.length === 0) return null
    this.raycaster.firstHitOnly = !this.sectionEnabled
    const intersections = this.raycaster.intersectObjects(targets, false)
    const hit = this.sectionEnabled
      ? intersections.find((candidate) => this.sectionPlane.distanceToPoint(candidate.point) >= -1e-5)
      : intersections[0]
    if (!hit || hit.faceIndex === undefined || hit.faceIndex === null) return null
    const hitInstance = ((hit.object as THREE.Mesh).userData as { instanceIndex?: number }).instanceIndex
    if (hitInstance !== undefined && settings.paintLockedInstances.includes(hitInstance)) return null
    return hit
  }

  private visibleSurfaceTargets(settings: ViewerSettings): THREE.Mesh[] {
    const targets: THREE.Mesh[] = []
    for (const entry of this.entries) {
      for (const mesh of entry.instances) {
        const instanceIndex = (mesh.userData as { instanceIndex: number }).instanceIndex
        if (
          this.instanceIsVisible(mesh) &&
          instanceParticipatesInFocusedPaint(instanceIndex, settings.activeInstance)
        ) targets.push(mesh)
      }
    }
    return targets
  }

  /** World-space px→mm factor at a given camera distance. */
  private worldPerPx(dist: number): number {
    return this.cameraNavigation.worldPerPixel(dist, this.canvasRect.height)
  }

  private clearFillPreview(): void {
    const preview = this.fillPreview
    if (!preview) return
    this.fillPreview = null
    for (const mesh of preview.meshes) mesh.removeFromParent()
    preview.geometry.dispose()
    preview.material.dispose()
  }

  private bucketRegion(
    entry: MeshEntry,
    seed: number,
    localHit: AdaptivePoint,
    settings: ViewerSettings
  ): BucketRegion {
    const region = selectAdaptiveFillRegion(
      seed,
      localHit,
      entry.sourcePositions,
      entry.sourceIndices,
      entry.adjacency,
      entry.faceNormals,
      {
        angleDeg: settings.fillMode === 'segment' ? settings.segmentAngleDeg : settings.fillAngleDeg,
        paintState: (tri) => this.hooks.paintState(entry.meshIndex, tri),
      }
    )
    const mirroredTris: number[] = []
    if (settings.symmetry !== 'off' && region.facets.length > 0) {
      const mirrorMap = this.mirrorMapFor(entry, settings.symmetry)
      const selectedSources = new Set(region.facets.map((facet) => facet.sourceTri))
      const mirrored = new Set<number>()
      for (const tri of selectedSources) {
        const mirror = mirrorMap[tri]
        if (mirror >= 0 && !selectedSources.has(mirror)) mirrored.add(mirror)
      }
      mirroredTris.push(...mirrored)
    }
    return { ...region, mirroredTris }
  }

  private creaseRegion(entry: MeshEntry, seed: number, settings: ViewerSettings): BucketRegion {
    const sourceTriangles = selectCreaseRegion(
      seed,
      entry.adjacency,
      entry.faceNormals,
      settings.regionAngleDeg
    )
    const selected = new Set(sourceTriangles)
    const mirroredTris: number[] = []
    if (settings.symmetry !== 'off') {
      const mirrorMap = this.mirrorMapFor(entry, settings.symmetry)
      for (const triangle of sourceTriangles) {
        const mirrored = mirrorMap[triangle]
        if (mirrored >= 0 && !selected.has(mirrored)) mirroredTris.push(mirrored)
      }
    }
    return {
      facets: sourceTriangles.map((sourceTri) => ({
        sourceTri,
        path: [],
        triangle: this.sourceTriangle(entry, sourceTri),
      })),
      seedPath: [],
      mirroredTris,
    }
  }

  private previewRgb(hex: string): [number, number, number] {
    const [r, g, b] = this.rgbFor(hex)
    const luminance = r * 0.2126 + g * 0.7152 + b * 0.0722
    if (luminance > 0.65) return [r * 0.55, g * 0.55, b * 0.55]
    return [r + (1 - r) * 0.35, g + (1 - g) * 0.35, b + (1 - b) * 0.35]
  }

  private updateFillPreview(hit: THREE.Intersection | null, settings: ViewerSettings): void {
    if (!hit || hit.faceIndex === undefined || hit.faceIndex === null) {
      this.clearFillPreview()
      return
    }
    const meshIndex = ((hit.object as THREE.Mesh).userData as { meshIndex: number }).meshIndex
    const entry = this.entries[meshIndex]
    if (!entry) {
      this.clearFillPreview()
      return
    }
    const seed = hit.faceIndex
    const mesh = hit.object as THREE.Mesh
    mesh.updateMatrixWorld()
    const localHit = hit.point.clone().applyMatrix4(new THREE.Matrix4().copy(mesh.matrixWorld).invert())
    const seedState = this.hooks.paintState(meshIndex, seed)
    const seedPath = settings.tool === 'region'
      ? ''
      : adaptiveLeafPathAtPoint(
        paintNodeFromState(seedState),
        this.sourceTriangle(entry, seed),
        localHit
      )?.join('.') ?? ''
    const signature = [
      meshIndex,
      settings.tool,
      settings.fillMode,
      settings.fillAngleDeg,
      settings.segmentAngleDeg,
      settings.regionAngleDeg,
      settings.activeColor,
      settings.symmetry,
    ].join('|')
    if (
      this.fillPreview?.entry === entry &&
      this.fillPreview.signature === signature &&
      this.fillPreview.seed === seed &&
      this.fillPreview.seedPath === seedPath
    ) return

    const region = settings.tool === 'region'
      ? this.creaseRegion(entry, seed, settings)
      : this.bucketRegion(entry, seed, localHit, settings)
    this.clearFillPreview()
    if (region.facets.length === 0) return

    const previewFacets: AdaptiveFillFacet[] = [...region.facets]
    for (const sourceTri of region.mirroredTris) {
      previewFacets.push({ sourceTri, path: [], triangle: this.sourceTriangle(entry, sourceTri) })
    }
    const positions = new Float32Array(previewFacets.length * 9)
    previewFacets.forEach((facet, facetIndex) => {
      facet.triangle.forEach((point, corner) => {
        const offset = facetIndex * 9 + corner * 3
        positions[offset] = point.x
        positions[offset + 1] = point.y
        positions[offset + 2] = point.z
      })
    })
    const geometry = new THREE.BufferGeometry()
    geometry.setAttribute('position', new THREE.BufferAttribute(positions, 3))
    const rgb = this.previewRgb(settings.activeColor)
    const material = new THREE.MeshBasicMaterial({
      color: new THREE.Color(rgb[0], rgb[1], rgb[2]),
      transparent: true,
      opacity: 0.72,
      side: THREE.DoubleSide,
      depthWrite: false,
      polygonOffset: true,
      polygonOffsetFactor: -4,
      polygonOffsetUnits: -4,
      clippingPlanes: this.sectionEnabled ? [this.sectionPlane] : [],
    })
    const meshes = entry.instances.map((instance) => {
      const preview = new THREE.Mesh(geometry, material)
      preview.raycast = () => {}
      preview.renderOrder = 2
      instance.add(preview)
      return preview
    })
    this.fillPreview = { entry, seed, seedPath, signature, geometry, material, meshes }
  }

  private hideAssemblyFaceHighlight(): void {
    this.assemblyFaceHighlight.visible = false
    this.assemblyFaceHighlightMesh = null
    this.assemblyFaceHighlightTriangles.clear()
  }

  private hideSurfaceIndicator(): void {
    this.hoverRing.visible = false
    this.hoverSphere.visible = false
    this.hideAssemblyFaceHighlight()
    this.hoverOnSurface = false
  }

  private resolveHeightBand(
    hit: THREE.Intersection | null,
    settings: ViewerSettings
  ): { start: number; end: number } | null {
    if (
      settings.heightBandPinned &&
      settings.heightBandStartMm !== null &&
      settings.heightBandEndMm !== null &&
      Number.isFinite(settings.heightBandStartMm) &&
      Number.isFinite(settings.heightBandEndMm)
    ) {
      const start = Math.min(settings.heightBandStartMm, settings.heightBandEndMm)
      return { start, end: Math.max(settings.heightBandStartMm, settings.heightBandEndMm, start + 0.001) }
    }
    if (!hit) return null
    const start = hit.point.z
    return { start, end: start + Math.max(settings.heightRangeMm, 0.001) }
  }

  private emitHeightPreview(start: number | null, end: number | null): void {
    const unchanged =
      start === null && end === null
        ? this.lastHeightPreviewStart === null && this.lastHeightPreviewEnd === null
        : this.lastHeightPreviewStart !== null &&
          this.lastHeightPreviewEnd !== null &&
          start !== null &&
          end !== null &&
          Math.abs(this.lastHeightPreviewStart - start) < 0.01 &&
          Math.abs(this.lastHeightPreviewEnd - end) < 0.01
    if (unchanged) return
    this.lastHeightPreviewStart = start
    this.lastHeightPreviewEnd = end
    this.hooks.onHeightPreview(start, end)
  }

  private hideHeightGhost(): void {
    this.heightGhost.visible = false
    this.emitHeightPreview(null, null)
  }

  private updateHeightGhost(hit: THREE.Intersection | null, settings: ViewerSettings): void {
    const band = this.resolveHeightBand(hit, settings)
    const root = this.activePlateRoot()
    if (!band || !root) {
      this.hideHeightGhost()
      return
    }

    const modelBounds = new THREE.Box3().setFromObject(root)
    if (modelBounds.isEmpty()) {
      this.hideHeightGhost()
      return
    }
    const size = modelBounds.getSize(new THREE.Vector3())
    const center = modelBounds.getCenter(new THREE.Vector3())
    const padding = Math.min(Math.max(Math.max(size.x, size.y) * 0.025, 0.8), 4)
    const width = Math.max(size.x + padding * 2, 1)
    const depth = Math.max(size.y + padding * 2, 1)
    const minX = center.x - width / 2
    const maxX = center.x + width / 2
    const minY = center.y - depth / 2
    const maxY = center.y + depth / 2

    this.heightGhostStart.position.set(center.x, center.y, band.start)
    this.heightGhostStart.scale.set(width, depth, 1)
    this.heightGhostEnd.position.set(center.x, center.y, band.end)
    this.heightGhostEnd.scale.set(width, depth, 1)
    this.heightGhostBounds.min.set(minX, minY, band.start)
    this.heightGhostBounds.max.set(maxX, maxY, band.end)
    this.heightGhostBox.updateMatrixWorld(true)
    this.heightGhost.visible = true
    this.emitHeightPreview(band.start, band.end)
  }

  private hideHoverIndicator(): void {
    this.hideSurfaceIndicator()
    this.clearFillPreview()
    const settings = this.hooks.settings()
    if (settings.tool === 'height' && settings.heightBandPinned) {
      this.updateHeightGhost(null, settings)
    } else {
      this.hideHeightGhost()
    }
  }

  /** Recompute bucket preview after tool, color, or fill-setting changes. */
  invalidatePaintPreview(): void {
    const hover = this.lastHoverPosition
    this.hideHoverIndicator()
    if (hover) this.pendingHover = { ...hover }
  }

  /**
   * Surface cursor at the raycast hit: a ring hugging the surface in the
   * color about to be painted, or a translucent ball for the sphere tool.
   * Shown while the Pencil hovers near the screen and during strokes.
   */
  private updateHoverIndicator(hit: THREE.Intersection | null, settings: ViewerSettings): void {
    if (settings.tool === 'height') {
      this.hideSurfaceIndicator()
      this.clearFillPreview()
      this.updateHeightGhost(hit, settings)
      return
    }
    this.hideHeightGhost()
    if (settings.tool === 'fill' || settings.tool === 'region') {
      this.hideSurfaceIndicator()
      this.updateFillPreview(hit, settings)
      return
    }
    this.clearFillPreview()
    const noIndicator =
      settings.tool === 'triangle' ||
      settings.tool === 'gap' ||
      settings.tool === 'lasso' ||
      settings.tool === 'picker'
    if (!hit || noIndicator || !hit.face) {
      this.hideSurfaceIndicator()
      return
    }
    this.lastHitDistance = hit.distance
    const color = settings.activeColor
    const hitMesh = hit.object as THREE.Mesh
    hitMesh.updateMatrixWorld()
    const normal = hit.face.normal
      .clone()
      .applyNormalMatrix(new THREE.Matrix3().getNormalMatrix(hitMesh.matrixWorld))
    if (settings.tool === 'sphere') {
      this.hoverRing.visible = false
      const s = Math.max(settings.sphereRadiusMm, 1e-3)
      this.hoverSphere.position.copy(hit.point)
      this.hoverSphere.scale.setScalar(s)
      this.hoverSphere.material.color.set(color)
      this.hoverSphere.visible = true
    } else {
      this.hoverSphere.visible = false
      const r = Math.max(settings.brushRadiusPx * this.worldPerPx(hit.distance), 1e-3)
      this.hoverRing.position.copy(hit.point).addScaledVector(normal, Math.max(r * 0.02, 0.1))
      this.hoverRing.quaternion.setFromUnitVectors(new THREE.Vector3(0, 0, 1), normal)
      this.hoverRing.scale.setScalar(r)
      this.hoverRing.material.color.set(color)
      this.hoverRing.visible = true
    }
    this.hoverOnSurface = true
  }

  /** Once per frame: project the hovering pointer onto the model. */
  private processHover(): void {
    if (!this.pendingHover) return
    const { x, y } = this.pendingHover
    this.pendingHover = null
    if (this.strokeActive) return // the paint path keeps the indicator fresh
    const settings = this.hooks.settings()
    this.updateHoverIndicator(this.raycastAt(x, y, settings), settings)
  }

  private paintAtClient(clientX: number, clientY: number): void {
    const settings = this.hooks.settings()
    const hit = this.raycastAt(clientX, clientY, settings)
    this.updateHoverIndicator(hit, settings)
    if (!hit) return

    const mesh = hit.object as THREE.Mesh
    const { meshIndex } = mesh.userData as { meshIndex: number }
    const entry = this.entries[meshIndex]
    const seed = hit.faceIndex!
    this.lastHitDistance = hit.distance

    const targetSlot = settings.tool === 'eraser' ? 0 : settings.activeSlot
    let adaptiveUpdates: { tri: number; state: PaintState | null }[] | null = null
    if (settings.tool === 'brush' || settings.tool === 'eraser') {
      let insideLines: ColorInsideLinesStroke | null = null
      if (settings.colorInsideLines) {
        const instanceIndex = (mesh.userData as { instanceIndex: number }).instanceIndex
        if (!this.colorInsideLinesStroke.active) {
          mesh.updateMatrixWorld()
          const localNormal = new THREE.Vector3().fromArray(entry.faceNormals, seed * 3)
          const worldNormal = localNormal
            .clone()
            .applyMatrix3(new THREE.Matrix3().getNormalMatrix(mesh.matrixWorld))
            .normalize()
          const depthProjection = worldNormal.applyMatrix3(
            new THREE.Matrix3().setFromMatrix4(mesh.matrixWorld).transpose()
          )
          this.colorInsideLinesStroke.begin({
            meshIndex,
            instanceIndex,
            seedTriangle: seed,
            adjacency: entry.adjacency,
            faceNormals: entry.faceNormals,
            positions: entry.geometry.getAttribute('position').array as Float32Array,
            mode: settings.colorInsideLinesMode,
            thresholdDeg: settings.colorInsideLinesThresholdDeg,
            depthMm: settings.colorInsideLinesDepthMm,
            depthProjection: [depthProjection.x, depthProjection.y, depthProjection.z],
          })
        }
        if (!this.colorInsideLinesStroke.matches(meshIndex, instanceIndex)) return
        insideLines = this.colorInsideLinesStroke
      }
      adaptiveUpdates = this.paintCircleAdaptive(
        entry,
        mesh,
        seed,
        clientX,
        clientY,
        hit.point,
        hit.face!.normal
          .clone()
          .applyNormalMatrix(new THREE.Matrix3().getNormalMatrix(mesh.matrixWorld)),
        hit.distance,
        targetSlot,
        insideLines
      )
    } else if (settings.tool === 'sphere') {
      adaptiveUpdates = this.paintSphereAdaptive(entry, mesh, hit.point, targetSlot)
    } else if (settings.tool === 'height') {
      const band = this.resolveHeightBand(hit, settings)
      if (!band) return
      const targets = this.entries.flatMap((targetEntry) =>
        targetEntry.instances.map((targetMesh) => ({
          instanceIndex: (targetMesh.userData as { instanceIndex: number }).instanceIndex,
          meshIndex: targetEntry.meshIndex,
          visible: this.instanceIsVisible(targetMesh) && !settings.paintLockedInstances.includes(
            (targetMesh.userData as { instanceIndex: number }).instanceIndex
          ),
          value: { entry: targetEntry, mesh: targetMesh },
        }))
      )
      const updatesByMesh = collectHeightPaintUpdates(
        targets,
        settings.activeInstance,
        (targetMeshIndex, tri) => this.hooks.paintState(targetMeshIndex, tri),
        ({ entry: targetEntry, mesh: targetMesh }, readState) =>
          this.paintHeightAdaptive(
            targetEntry,
            targetMesh,
            band.start,
            band.end - band.start,
            targetSlot,
            readState
          )
      )
      for (const [targetMeshIndex, updates] of updatesByMesh) {
        this.commitAdaptiveUpdates(this.entries[targetMeshIndex], updates, settings.symmetry)
      }
      return
    } else if (settings.tool === 'triangle') {
      adaptiveUpdates = this.paintPointerAdaptive(entry, mesh, seed, hit.point, targetSlot)
    }
    if (adaptiveUpdates) {
      this.commitAdaptiveUpdates(entry, adaptiveUpdates, settings.symmetry)
      return
    }

    if (settings.tool === 'region') {
      const region = this.creaseRegion(entry, seed, settings)
      const triangles = new Set(region.facets.map((facet) => facet.sourceTri))
      for (const mirrored of region.mirroredTris) triangles.add(mirrored)
      this.clearFillPreview()
      if (triangles.size > 0) this.hooks.onPaintTriangles(meshIndex, [...triangles])
      return
    }

    if (settings.tool === 'fill') {
      mesh.updateMatrixWorld()
      const localHit = hit.point.clone().applyMatrix4(new THREE.Matrix4().copy(mesh.matrixWorld).invert())
      const region = this.bucketRegion(entry, seed, localHit, settings)
      const pathsByTri = new Map<number, Set<string>>()
      for (const facet of region.facets) {
        let paths = pathsByTri.get(facet.sourceTri)
        if (!paths) {
          paths = new Set()
          pathsByTri.set(facet.sourceTri, paths)
        }
        paths.add(facet.path.join('.'))
      }
      const updates: { tri: number; state: PaintState | null }[] = []
      for (const [tri, paths] of pathsByTri) {
        const current = this.hooks.paintState(meshIndex, tri)
        const nextNode = repaintAdaptiveLeaves(paintNodeFromState(current), paths, targetSlot)
        const state = stateFromPaintNode(nextNode)
        if (!statesEqual(current, state)) updates.push({ tri, state })
      }
      this.clearFillPreview()
      if (updates.length > 0) this.hooks.onPaintStates(meshIndex, updates)
      if (region.mirroredTris.length > 0) this.hooks.onPaintTriangles(meshIndex, region.mirroredTris)
      return
    }

    let tris = [seed]
    if (settings.symmetry !== 'off') {
      const map = this.mirrorMapFor(entry, settings.symmetry)
      const set = new Set(tris)
      for (const t of tris) {
        const m = map[t]
        if (m >= 0) set.add(m)
      }
      tris = Array.from(set)
    }
    if (tris.length > 0) this.hooks.onPaintTriangles(meshIndex, tris)
  }

  private adaptiveUpdatesFor(
    entry: MeshEntry,
    tris: number[],
    slot: number,
    options: Parameters<typeof paintAdaptiveNode>[3],
    readState?: (tri: number) => PaintState | null
  ): { tri: number; state: PaintState | null }[] {
    const updates: { tri: number; state: PaintState | null }[] = []
    for (const tri of tris) {
      const current = readState ? readState(tri) : this.hooks.paintState(entry.meshIndex, tri)
      const currentNode = paintNodeFromState(current)
      const nextNode = paintAdaptiveNode(
        currentNode,
        this.sourceTriangle(entry, tri),
        slot,
        {...options, maxDepth: Math.min(options.maxDepth, this.hooks.paintMaxDepth?.(entry.meshIndex, tri) ?? options.maxDepth)}
      )
      if (nextNode === currentNode) continue
      const state = stateFromPaintNode(nextNode)
      if (!statesEqual(current, state)) updates.push({ tri, state })
    }
    return updates
  }

  private commitAdaptiveUpdates(
    entry: MeshEntry,
    updates: { tri: number; state: PaintState | null }[],
    symmetry: ViewerSettings['symmetry']
  ): void {
    if (updates.length === 0) return
    const byTri = new Map(updates.map((update) => [update.tri, update]))
    if (symmetry !== 'off') {
      const mirror = this.mirrorMapFor(entry, symmetry)
      for (const update of updates) {
        const mirrored = mirror[update.tri]
        if (mirrored < 0 || byTri.has(mirrored)) continue
        if (!statesEqual(this.hooks.paintState(entry.meshIndex, mirrored), update.state)) {
          byTri.set(mirrored, { tri: mirrored, state: update.state })
        }
      }
    }
    this.hooks.onPaintStates(entry.meshIndex, [...byTri.values()])
  }

  private effectiveBrushRadius(settings: ViewerSettings): number {
    let radius = settings.brushRadiusPx
    if (settings.pressureSize && this.strokePointerType === 'pen') {
      const scaled = settings.brushRadiusPx * (0.35 + 1.3 * this.strokePressure)
      radius = Math.min(Math.max(scaled, 4), settings.brushRadiusPx * 3)
    }
    return radius
  }

  private projectAdaptivePoint(point: AdaptivePoint, matrixWorld: THREE.Matrix4): ScreenPoint {
    const rect = this.canvasRect
    const ndc = new THREE.Vector3(point.x, point.y, point.z).applyMatrix4(matrixWorld).project(this.camera)
    return { x: (ndc.x * 0.5 + 0.5) * rect.width, y: (-ndc.y * 0.5 + 0.5) * rect.height }
  }

  private projectAdaptiveTriangleToSurface(
    triangle: AdaptiveTriangle,
    matrixWorld: THREE.Matrix4,
    frame: SurfaceBrushFrame
  ): [ScreenPoint, ScreenPoint, ScreenPoint] {
    return triangle.map((point) => {
      const world = new THREE.Vector3(point.x, point.y, point.z).applyMatrix4(matrixWorld)
      return projectWorldPointToSurfaceBrush(world, frame)
    }) as [ScreenPoint, ScreenPoint, ScreenPoint]
  }

  private paintCircleAdaptive(
    entry: MeshEntry,
    mesh: THREE.Mesh,
    seed: number,
    clientX: number,
    clientY: number,
    hitPoint: THREE.Vector3,
    hitNormal: THREE.Vector3,
    hitDistance: number,
    slot: number,
    insideLines: ColorInsideLinesStroke | null = null
  ): { tri: number; state: PaintState | null }[] {
    const settings = this.hooks.settings()
    const radiusPx = this.effectiveBrushRadius(settings)
    const screenCenter = { x: clientX - this.canvasRect.left, y: clientY - this.canvasRect.top }
    const worldPerPixel = this.worldPerPx(hitDistance)
    const radius = Math.max(radiusPx * worldPerPixel, 1e-3)
    const center = { x: 0, y: 0 }
    const surfaceFrame = createSurfaceBrushFrame(hitPoint, hitNormal, radius)
    const adaptiveEdge = Math.max(ADAPTIVE_EDGE_PX * worldPerPixel, 1e-6)
    mesh.updateMatrixWorld()
    const candidates = this.gatherBrush(entry, mesh, seed, surfaceFrame)
    const surfaceTargets = this.visibleSurfaceTargets(settings)
    const competingSurface = brushTouchesCompetingSurface(
      this.raycaster,
      this.camera,
      surfaceTargets,
      mesh,
      { width: this.canvasRect.width, height: this.canvasRect.height },
      screenCenter,
      radiusPx,
      this.sectionEnabled
        ? (candidate) => this.sectionPlane.distanceToPoint(candidate.point) >= -1e-5
        : undefined
    )
    const sectionAccept = this.sectionEnabled
      ? (candidate: THREE.Intersection) => this.sectionPlane.distanceToPoint(candidate.point) >= -1e-5
      : undefined
    const firstSurface = competingSurface
      ? new BrushVisibilityCache(
          this.raycaster,
          this.camera,
          surfaceTargets,
          { width: this.canvasRect.width, height: this.canvasRect.height },
          Math.max(ADAPTIVE_EDGE_PX, radiusPx / 24),
          sectionAccept
        )
      : null
    let lastSurfaceTriangle: AdaptiveTriangle | null = null
    let lastSurface: [ScreenPoint, ScreenPoint, ScreenPoint] | null = null
    const surface = (triangle: AdaptiveTriangle): [ScreenPoint, ScreenPoint, ScreenPoint] => {
      if (triangle !== lastSurfaceTriangle) {
        lastSurfaceTriangle = triangle
        lastSurface = this.projectAdaptiveTriangleToSurface(triangle, mesh.matrixWorld, surfaceFrame)
      }
      return lastSurface!
    }
    const updates: { tri: number; state: PaintState | null }[] = []
    const instanceIndex = (mesh.userData as { instanceIndex: number }).instanceIndex
    for (const candidate of candidates) {
      const sourceTri = candidate.tri
      if (insideLines && !insideLines.allows(entry.meshIndex, instanceIndex, sourceTri)) continue
      const sourceTriangle = candidate.triangle
      lastSurfaceTriangle = sourceTriangle
      lastSurface = candidate.surface
      const visibleAt = (point: AdaptivePoint): boolean => {
        if (!firstSurface) return true
        const projected = this.projectAdaptivePoint(point, mesh.matrixWorld)
        const world = this.occlusionWorld.set(point.x, point.y, point.z).applyMatrix4(mesh.matrixWorld)
        return firstSurface.isVisible(projected, world)
      }
      const centroidOf = (triangle: AdaptiveTriangle): AdaptivePoint => ({
        x: (triangle[0].x + triangle[1].x + triangle[2].x) / 3,
        y: (triangle[0].y + triangle[1].y + triangle[2].y) / 3,
        z: (triangle[0].z + triangle[1].z + triangle[2].z) / 3,
      })
      const midpointOf = (a: AdaptivePoint, b: AdaptivePoint): AdaptivePoint => ({
        x: (a.x + b.x) / 2,
        y: (a.y + b.y) / 2,
        z: (a.z + b.z) / 2,
      })
      const current = this.hooks.paintState(entry.meshIndex, sourceTri)
      const projected = candidate.surface
      const coverage = candidate.coverage
      const maxEdge = candidate.maxEdge
      // Dense STL facets already smaller than adaptive render resolution.
      // Resolve them directly using data gathered during BFS: no second root
      // projection, seven-sample classifier, or recursive tree machinery.
      if (maxEdge <= adaptiveEdge) {
        const centroid = centroidOf(sourceTriangle)
        const surfaceCentroid = {
          x: (projected[0].x + projected[1].x + projected[2].x) / 3,
          y: (projected[0].y + projected[1].y + projected[2].y) / 3,
        }
        const included =
          coverage === 'inside' ||
          Math.hypot(surfaceCentroid.x, surfaceCentroid.y) <= radius ||
          pointInBrushTriangle(center, projected)
        if (!included || (competingSurface && !visibleAt(centroid))) continue
        const state: PaintState | null = slot === 0 ? null : { kind: 'whole', slot }
        if (!statesEqual(current, state)) updates.push({ tri: sourceTri, state })
        continue
      }
      const currentNode = paintNodeFromState(current)
      const nextNode = paintOcclusionAwareNode(currentNode, sourceTriangle, slot, {
        occlusion: competingSurface,
        brushCoverage: (triangle) => circleTriangleCoverage(center, radius, surface(triangle)),
        shouldSplit: (triangle) => maxBrushTriangleEdge(surface(triangle)) > adaptiveEdge,
        includeBrushTerminal: (triangle) => {
          const projected = surface(triangle)
          const centroid = {
            x: (projected[0].x + projected[1].x + projected[2].x) / 3,
            y: (projected[0].y + projected[1].y + projected[2].y) / 3,
          }
          const inside =
            Math.hypot(centroid.x, centroid.y) <= radius ||
            pointInBrushTriangle(center, projected)
          return inside
        },
        visibilitySamples: (triangle) => [
          visibleAt(triangle[0]),
          visibleAt(triangle[1]),
          visibleAt(triangle[2]),
          visibleAt(midpointOf(triangle[0], triangle[1])),
          visibleAt(midpointOf(triangle[1], triangle[2])),
          visibleAt(midpointOf(triangle[2], triangle[0])),
          visibleAt(centroidOf(triangle)),
        ],
        terminalVisible: (triangle) => visibleAt(centroidOf(triangle)),
        maxDepth: Math.min(ADAPTIVE_MAX_DEPTH, this.hooks.paintMaxDepth?.(entry.meshIndex, sourceTri) ?? ADAPTIVE_MAX_DEPTH),
      })
      if (nextNode === currentNode) continue
      const state = stateFromPaintNode(nextNode)
      if (!statesEqual(current, state)) updates.push({ tri: sourceTri, state })
    }
    return updates
  }

  private paintSphereAdaptive(
    entry: MeshEntry,
    mesh: THREE.Mesh,
    hitPoint: THREE.Vector3,
    slot: number
  ): { tri: number; state: PaintState | null }[] {
    mesh.updateMatrixWorld()
    const inverse = new THREE.Matrix4().copy(mesh.matrixWorld).invert()
    const center = hitPoint.clone().applyMatrix4(inverse)
    const scale = new THREE.Vector3().setFromMatrixScale(mesh.matrixWorld)
    const averageScale = Math.max((scale.x + scale.y + scale.z) / 3, 1e-6)
    const radius = this.hooks.settings().sphereRadiusMm / averageScale
    const radius2 = radius * radius
    const candidates = this.gatherSphere(entry, mesh, hitPoint)
    const a = new THREE.Vector3()
    const b = new THREE.Vector3()
    const c = new THREE.Vector3()
    const closest = new THREE.Vector3()
    const threeTriangle = new THREE.Triangle()
    const setTriangle = (triangle: AdaptiveTriangle): THREE.Triangle =>
      threeTriangle.set(
        a.set(triangle[0].x, triangle[0].y, triangle[0].z),
        b.set(triangle[1].x, triangle[1].y, triangle[1].z),
        c.set(triangle[2].x, triangle[2].y, triangle[2].z)
      )
    const edgeLimit = Math.min(radius / 5, 0.2 / averageScale)
    return this.adaptiveUpdatesFor(entry, candidates, slot, {
      classify: (triangle) => {
        const verticesInside = triangle.every(
          (point) =>
            (point.x - center.x) ** 2 + (point.y - center.y) ** 2 + (point.z - center.z) ** 2 <= radius2
        )
        if (verticesInside) return 'inside'
        setTriangle(triangle).closestPointToPoint(center, closest)
        return closest.distanceToSquared(center) <= radius2 ? 'boundary' : 'outside'
      },
      shouldSplit: (triangle) => {
        const edges = [
          [triangle[0], triangle[1]],
          [triangle[1], triangle[2]],
          [triangle[2], triangle[0]],
        ] as const
        return edges.some(([p, q]) => Math.hypot(p.x - q.x, p.y - q.y, p.z - q.z) > edgeLimit)
      },
      includeTerminal: (triangle) => {
        setTriangle(triangle).closestPointToPoint(center, closest)
        return closest.distanceToSquared(center) <= radius2
      },
      maxDepth: ADAPTIVE_MAX_DEPTH,
    })
  }

  private paintHeightAdaptive(
    entry: MeshEntry,
    mesh: THREE.Mesh,
    bottomZ: number,
    heightMm: number,
    slot: number,
    readState?: (tri: number) => PaintState | null
  ): { tri: number; state: PaintState | null }[] {
    mesh.updateMatrixWorld()
    const topZ = bottomZ + Math.max(heightMm, 0.001)
    const candidates = this.gatherHeightRange(entry, mesh, bottomZ, heightMm)
    const world = (point: AdaptivePoint) =>
      new THREE.Vector3(point.x, point.y, point.z).applyMatrix4(mesh.matrixWorld)
    return this.adaptiveUpdatesFor(entry, candidates, slot, {
      classify: (triangle) => {
        const z = triangle.map((point) => world(point).z)
        if (z.every((value) => value >= bottomZ && value <= topZ)) return 'inside'
        if (Math.max(...z) < bottomZ || Math.min(...z) > topZ) return 'outside'
        return 'boundary'
      },
      shouldSplit: (triangle) => {
        const points = triangle.map(world)
        return points.some((point, index) => point.distanceTo(points[(index + 1) % 3]) > 0.2)
      },
      includeTerminal: (triangle) => {
        const z = triangle.reduce((sum, point) => sum + world(point).z, 0) / 3
        return z >= bottomZ && z <= topZ
      },
      maxDepth: ADAPTIVE_MAX_DEPTH,
    }, readState)
  }

  private paintPointerAdaptive(
    entry: MeshEntry,
    mesh: THREE.Mesh,
    seed: number,
    hitPoint: THREE.Vector3,
    slot: number
  ): { tri: number; state: PaintState | null }[] {
    mesh.updateMatrixWorld()
    const localHit = hitPoint.clone().applyMatrix4(new THREE.Matrix4().copy(mesh.matrixWorld).invert())
    const triangle3 = new THREE.Triangle()
    const contains = (triangle: AdaptiveTriangle): boolean =>
      triangle3
        .set(
          new THREE.Vector3(triangle[0].x, triangle[0].y, triangle[0].z),
          new THREE.Vector3(triangle[1].x, triangle[1].y, triangle[1].z),
          new THREE.Vector3(triangle[2].x, triangle[2].y, triangle[2].z)
        )
        .containsPoint(localHit)
    return this.adaptiveUpdatesFor(entry, [seed], slot, {
      classify: (triangle) => (contains(triangle) ? 'boundary' : 'outside'),
      shouldSplit: () => false,
      includeTerminal: contains,
      maxDepth: ADAPTIVE_MAX_DEPTH,
    })
  }

  /**
   * All triangles touching a world-space sphere around the hit point —
   * connectivity and facing are ignored, so thin walls get painted through
   * to the back side, matching the slicer's sphere tool.
   */
  private gatherSphere(entry: MeshEntry, mesh: THREE.Mesh, hitPoint: THREE.Vector3): number[] {
    const settings = this.hooks.settings()
    mesh.updateMatrixWorld()
    const inv = new THREE.Matrix4().copy(mesh.matrixWorld).invert()
    const center = hitPoint.clone().applyMatrix4(inv)
    const scale = new THREE.Vector3().setFromMatrixScale(mesh.matrixWorld)
    const radius = settings.sphereRadiusMm / Math.max((scale.x + scale.y + scale.z) / 3, 1e-6)
    const sphere = new THREE.Sphere(center, radius)
    const r2 = radius * radius
    const closest = new THREE.Vector3()
    const tris: number[] = []
    entry.bvh.shapecast({
      intersectsBounds: (box) => box.intersectsSphere(sphere),
      // shapecast already reports original triangle indices in indirect mode
      intersectsTriangle: (tri, triIndex) => {
        tri.closestPointToPoint(center, closest)
        if (closest.distanceToSquared(center) <= r2) tris.push(triIndex)
        return false
      },
    })
    return tris
  }

  /** Every facet intersecting [cursor Z, cursor Z + height], including hidden/back faces. */
  private gatherHeightRange(
    entry: MeshEntry,
    mesh: THREE.Mesh,
    bottomZ: number,
    heightMm: number
  ): number[] {
    mesh.updateMatrixWorld()
    const topZ = bottomZ + Math.max(heightMm, 0.001)
    const positions = entry.geometry.getAttribute('position').array as Float32Array
    const point = new THREE.Vector3()
    const tris: number[] = []
    for (let t = 0; t < entry.triCount; t++) {
      let minZ = Infinity
      let maxZ = -Infinity
      for (let v = 0; v < 3; v++) {
        const o = t * 9 + v * 3
        point.fromArray(positions, o).applyMatrix4(mesh.matrixWorld)
        minZ = Math.min(minZ, point.z)
        maxZ = Math.max(maxZ, point.z)
      }
      if (maxZ >= bottomZ && minZ <= topZ) tris.push(t)
    }
    return tris
  }

  /**
   * BFS outward from hit triangle, accepting source facets intersecting the
   * surface-oriented brush circle and facing camera. Boundary facets then
   * receive recursive virtual subdivision. Expansion only continues through
   * accepted triangles, keeping work proportional to brush footprint.
   */
  private gatherBrush(
    entry: MeshEntry,
    mesh: THREE.Mesh,
    seed: number,
    surfaceFrame: SurfaceBrushFrame
  ): BrushCandidate[] {
    mesh.updateMatrixWorld()
    const mw = mesh.matrixWorld
    const nm = this.brushNormalMatrix.getNormalMatrix(mw)
    const camPos = this.camera.position
    const world = this.brushWorld
    const normal = this.brushNormal
    const toTri = this.brushToTriangle

    const accepted = this.brushAccepted
    accepted.length = 0
    const visited = entry.brushVisitMarks
    entry.brushVisitId = (entry.brushVisitId + 1) & 0xffff
    if (entry.brushVisitId === 0) {
      visited.fill(0)
      entry.brushVisitId = 1
    }
    const visitId = entry.brushVisitId
    const queue = this.brushQueue
    queue.length = 0
    queue.push(seed)
    visited[seed] = visitId

    const test = (t: number, requireFront = true): BrushCandidate | null => {
      normal.fromArray(entry.faceNormals, t * 3).applyMatrix3(nm)
      world.fromArray(entry.centroids, t * 3).applyMatrix4(mw)
      toTri.copy(world).sub(camPos)
      if (requireFront && normal.dot(toTri) >= 0) return null
      const triangle = this.sourceTriangle(entry, t)
      const surface = this.projectAdaptiveTriangleToSurface(triangle, mw, surfaceFrame)
      const coverage = circleTriangleCoverage({ x: 0, y: 0 }, surfaceFrame.radius, surface)
      if (coverage === 'outside') return null
      return { tri: t, triangle, surface, coverage, maxEdge: maxBrushTriangleEdge(surface) }
    }

    while (queue.length > 0) {
      const t = queue.pop()!
      const candidate = test(t, t !== seed)
      if (!candidate) continue
      accepted.push(candidate)
      for (let i = 0; i < 3; i++) {
        const n = entry.adjacency[t * 3 + i]
        if (n >= 0 && visited[n] !== visitId) {
          visited[n] = visitId
          queue.push(n)
        }
      }
    }
    return accepted
  }
}
