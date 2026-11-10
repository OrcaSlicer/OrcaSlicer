<script setup lang="ts">
import { nextTick, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import ImageCanvasHandles from './components/ImageCanvasHandles.vue'
import ExportDialog from './components/ExportDialog.vue'
import ImageOverlayPanel from './components/ImageOverlayPanel.vue'
import ObjectPanel from './components/ObjectPanel.vue'
import AssemblyPanel from './components/AssemblyPanel.vue'
import AssemblyToolRail from './components/AssemblyToolRail.vue'
import MultiSceneImportDialog from './components/MultiSceneImportDialog.vue'
import MeshReduceDialog, { type MeshReducePart } from './components/MeshReduceDialog.vue'
import Palette from './components/Palette.vue'
import PaintScopeIndicator from './components/PaintScopeIndicator.vue'
import PlateNavigator from './components/PlateNavigator.vue'
import SceneImportDialog from './components/SceneImportDialog.vue'
import UnsavedChangesDialog from './components/UnsavedChangesDialog.vue'
import ShortcutPanel from './components/ShortcutPanel.vue'
import SmartPanel from './components/SmartPanel.vue'
import PrintRealityPanel from './components/PrintRealityPanel.vue'
import VectorDecalDialog from './components/VectorDecalDialog.vue'
import Toolbar from '../../PorcaToolbar.vue'
import PorcaPalette from '../../PorcaPalette.vue'
import {session} from '../../porca-runtime.ts'
import {buildGeneratedDocument} from './core/threemf/skeleton.ts'
const porcaBridge = session.bridge!
let porcaSubmission: string | null = null
import ToolRail from './components/ToolRail.vue'
import ToolOptions from './components/ToolOptions.vue'
import TooltipLayer from './components/TooltipLayer.vue'
import WorkspaceSwitcher from './components/WorkspaceSwitcher.vue'
import ViewCompass from './components/ViewCompass.vue'
import { CommandHistory, type HistoryCommand } from './core/history.ts'
import { workspaceRegionOf } from './core/workspace.ts'
import type { CameraViewFrame, ViewDirection } from './core/view-compass.ts'
import { statesEqual, type PaintDiff } from './core/paint/history.ts'
import { PaintDocumentEdits } from './core/paint/document-edits.ts'
import {
  planObjectColorMap,
  planObjectColorRemap,
  planWholeObjectColor,
  type ObjectPaintPlan,
} from './core/paint/object-operations.ts'
import {
  applyImageSetVisibility,
  MAX_COMPOSITED_IMAGE_LAYERS,
  orderImageLayers,
} from './core/image/layers.ts'
import {
  ImageWorkspaceHistory,
  type ImageWorkspaceSnapshot,
} from './core/image/workspace-history.ts'
import type { ProjectedRasterLayer, RasterImage } from './core/image/bake.ts'
import { extractImageFilamentColors } from './core/image/palette.ts'
import { buildTextDecalSvg } from './core/image/vector.ts'
import { sanitizeSvgSource } from './core/image/svg-sanitize.ts'
import {
  MAX_IMAGE_FILE_BYTES,
  validateImageDimensions,
  validateImageFileSize,
} from './core/import-limits.ts'
import { isolateSharedInstanceMeshes } from './core/instance-paint.ts'
import {
  PAINTMESH_PROJECT_PATH,
  PAINTMESH_PROJECT_PREFIX,
  encodePaintMeshProject,
  paintMeshImagePath,
  paintMeshProjectFileName,
  type PaintMeshProjectData,
} from './core/project.ts'
import { resolveShortcut, type ShortcutCommand } from './core/shortcuts.ts'
import { mapAdaptiveSlots, maxAdaptiveSlot, stateFromPaintNode } from './core/paint/adaptive.ts'
import type { PrinterExportProfile } from './core/printer-profiles.ts'
import { parseModelFile } from './core/model-import.ts'
import { buildPaintedArchive, paintedFileName } from './core/threemf/export.ts'
import { encodeAdaptivePaint, encodeWholeTriangle } from './core/threemf/paint.ts'
import { subdivideDocument } from './core/threemf/subdivide.ts'
import {
  addDocumentToScene,
  importDocumentBatch,
  type BatchLayoutMode,
} from './core/threemf/merge.ts'
import type { Document3MF, PaintState } from './core/types.ts'
import type { RealityMeshInput, RealityReport } from './core/print/reality.ts'
import { estimateToolChangeCost } from './core/print/cost.ts'
import { saveBinaryFile } from './platform/files.ts'
import { exampleCup } from './core/example.ts'
import { browserDraftStorage, DraftRecovery, type PaintMeshDraft } from './platform/recovery.ts'
import {
  DEFAULT_FIRST_FILAMENT_COLOR,
  createDefaultFilamentPalette,
  MAX_SLOTS,
  store,
  type AssemblyTransform,
  type FilamentSlot,
  type ImageOverlay,
  type ImageScreenFrame,
  type LayoutView,
  type Tool,
  type VectorTextStyle,
} from './store.ts'
import { Viewer, type SmartKind } from './viewer/viewer.ts'

const SUBDIVIDED_COLOR = '#8672b5'
/** Everything outside the isolated slot is flattened to this while a dot is held. */
const ISOLATE_DIM_COLOR = '#25282e'
const EXTRA_SLOT_COLORS = ['#ff8c1a', '#12b5cb', '#a64ca6', '#7d7d7d', '#111111', '#ffffff']

const canvasEl = ref<HTMLCanvasElement | null>(null)
const fileInput = ref<HTMLInputElement | null>(null)
const recoveryDraft = ref<PaintMeshDraft | null>(null)
const recoveryChecking = ref(true)
const recoveryNotice = ref('')
const draftStorage = browserDraftStorage(location.pathname)
const recovery = new DraftRecovery(draftStorage, snapshotDraft, state => {
  recoveryNotice.value = state === 'saved'
    ? 'Draft saved on this device.'
    : state === 'pending' ? 'Updating your recovery copy…'
    : 'Download your draft to keep this painting.'
})
const imageInput = ref<HTMLInputElement | null>(null)
const objectPanelOpen = ref(false)
const compactControlsQuery = window.matchMedia('(max-width: 900px)')
const compactControls = ref(compactControlsQuery.matches)
const paintingControlsOpen = ref(false)
const paintingControlsClose = ref<HTMLButtonElement | null>(null)
function updateCompactControls(event: MediaQueryListEvent): void {
  compactControls.value = event.matches
  paintingControlsOpen.value = false
}
async function togglePaintingControls(): Promise<void> {
  paintingControlsOpen.value = !paintingControlsOpen.value
  await nextTick()
  if (paintingControlsOpen.value) paintingControlsClose.value?.focus()
  else document.querySelector<HTMLButtonElement>('.painting-controls-action')?.focus()
}
onMounted(() => compactControlsQuery.addEventListener('change', updateCompactControls))
onBeforeUnmount(() => compactControlsQuery.removeEventListener('change', updateCompactControls))
const exportPanelOpen = ref(false)
const shortcutPanelOpen = ref(false)
const meshReduceOpen = ref(false)
const meshReduceParts = ref<MeshReducePart[]>([])
const meshReduceInitialIndex = ref(0)
const meshReduceNotice = ref<string | null>(null)
const printRealityReport = ref<RealityReport | null>(null)
const vectorDialogOpen = ref(false)
const cameraView = ref<CameraViewFrame>({
  direction: [0.55, -1, 0.65],
  up: [0, 0, 1],
})
const vectorEditingOverlayId = ref<number | null>(null)
let printRealityStates: (PaintState | null)[][] | null = null
let printRealityIssueKeys = new Set<string>()
const pendingSceneFile = ref<File | null>(null)
const pendingMultiSceneFiles = ref<File[]>([])
let pendingBatchImageFiles: File[] = []
const unsavedChangesOpen = ref(false)
const queuedSceneFiles: File[] = []
const allImageUrls = new Set<string>()
const imageWorkspaceHistory = new ImageWorkspaceHistory(store, allImageUrls, (url) => {
  URL.revokeObjectURL(url)
})
let nextImageOverlayId = 1
let nextImageLayerSetId = 1
let nextAssemblyPoseId = 1
let pendingDestructiveAction: (() => Promise<void>) | null = null
let suppressDirtyTracking = false
let documentLoadGeneration = 0
let exportInFlight = false
let imageImportQueue: Promise<void> = Promise.resolve()

let viewer: Viewer | null = null
let paletteRefreshTimer: number | null = null
let toolCostTimer: number | null = null
let doc: Document3MF | null = null
let paintDocument: PaintDocumentEdits | null = null
const history = new CommandHistory()
let strokeDiffs: PaintDiff[] = []

function toggleObjectPanel(): void {
  const open = !objectPanelOpen.value
  objectPanelOpen.value = open
  if (open && store.mode !== 'assemble') store.mode = 'orbit'
}

function effectiveState(meshIndex: number, tri: number): PaintState | null {
  return paintDocument?.state(meshIndex, tri) ?? null
}

function refreshToolCostEstimate(): void { toolCostTimer = null }

function scheduleToolCostEstimate(): void {
  if (toolCostTimer !== null) window.clearTimeout(toolCostTimer)
  toolCostTimer = window.setTimeout(refreshToolCostEstimate, 80)
}

/** Unannotated 3MF facets print with extruder 1. Viewport mirrors that. */
function firstFilamentColor(): string {
  return store.palette[0]?.color ?? DEFAULT_FIRST_FILAMENT_COLOR
}

function hexForState(state: PaintState | null): string {
  if (state === null) return firstFilamentColor()
  if (state.kind === 'subdivided' || state.kind === 'adaptive') return SUBDIVIDED_COLOR
  if (state.slot < 1) return firstFilamentColor()
  return store.palette[state.slot - 1]?.color ?? firstFilamentColor()
}

function colorFor(meshIndex: number, tri: number): string {
  return hexForState(effectiveState(meshIndex, tri))
}

function displayHexForState(state: PaintState | null): string {
  return store.paintLayerVisible ? hexForState(state) : firstFilamentColor()
}

function displayColorFor(meshIndex: number, tri: number): string {
  if (store.printRealityOpen) {
    if (store.printRealityMode === 'original') return hexForState(paintDocument?.originalState(meshIndex, tri) ?? null)
    if (store.printRealityMode === 'slicer' && printRealityIssueKeys.has(`${meshIndex}:${tri}`)) return '#ff4e68'
    const color = store.paintLayerVisible ? colorFor(meshIndex, tri) : firstFilamentColor()
    if (store.printRealityMode === 'physical') return blendHex(color, '#d7d2c8', 0.18)
    return color
  }
  return store.paintLayerVisible ? colorFor(meshIndex, tri) : firstFilamentColor()
}

function blendHex(a: string, b: string, amount: number): string {
  const parse = (value: string) => [1, 3, 5].map((start) => Number.parseInt(value.slice(start, start + 2), 16))
  const aa = parse(a)
  const bb = parse(b)
  return `#${aa.map((value, index) => Math.round(value * (1 - amount) + bb[index] * amount).toString(16).padStart(2, '0')).join('')}`
}

/** Stable key of a triangle's current paint — fill will not cross a change. */
function paintKey(meshIndex: number, tri: number): string {
  const state = effectiveState(meshIndex, tri)
  if (state === null) return ''
  if (state.kind === 'whole') return `w${state.slot}`
  return state.kind === 'adaptive' ? `a${encodeAdaptivePaint(state.tree)}` : `s${state.raw}`
}

function setEdit(meshIndex: number, tri: number, state: PaintState | null): void {
  const mutation = paintDocument?.set(meshIndex, tri, state)
  if (!mutation?.changed) return
  store.subdividedCount += mutation.subdividedDelta
  markDocumentDirty()
}

function meshIndexForInstance(instanceIndex: number): number {
  if (!doc || !Number.isInteger(instanceIndex)) return -1
  const mesh = doc.instances[instanceIndex]?.mesh
  return mesh ? doc.meshes.indexOf(mesh) : -1
}

function instanceIndexForMesh(meshIndex: number): number {
  if (!doc || !doc.meshes[meshIndex]) return -1
  return doc.instances.findIndex((instance) => instance.mesh === doc!.meshes[meshIndex])
}

function meshPaintLocked(meshIndex: number): boolean {
  const instanceIndex = instanceIndexForMesh(meshIndex)
  return instanceIndex >= 0 && store.paintLockedInstances.includes(instanceIndex)
}

function syncHistoryFlags(): void {
  store.canUndo = history.canUndo
  store.canRedo = history.canRedo
}

function markDocumentDirty(): void {
  if (doc && !suppressDirtyTracking) {
    store.documentDirty = true
    recovery.changed()
  }
}

function pushHistoryCommand(command: HistoryCommand): void {
  history.push(command)
  markDocumentDirty()
  scheduleToolCostEstimate()
}

function pushPaintCommand(label: string, diffs: PaintDiff[]): void {
  if (diffs.length === 0) return
  pushHistoryCommand({
    label,
    undo: () => applyDiffs(diffs, 'before'),
    redo: () => applyDiffs(diffs, 'after'),
  })
  syncHistoryFlags()
}

function captureImageWorkspace(): ImageWorkspaceSnapshot {
  return imageWorkspaceHistory.capture()
}

function restoreImageWorkspace(snapshot: ImageWorkspaceSnapshot): void {
  imageWorkspaceHistory.restore(snapshot)
}

function pushImageWorkspaceCommand(label: string, before: ImageWorkspaceSnapshot): void {
  const command = imageWorkspaceHistory.createCommand(label, before)
  if (!command) return
  pushHistoryCommand(command)
  syncHistoryFlags()
}

let pendingImageEdit: ImageWorkspaceSnapshot | null = null

function beginImageEdit(): void {
  pendingImageEdit ??= captureImageWorkspace()
}

function commitImageEdit(label = 'Edit image layer'): void {
  const before = pendingImageEdit
  pendingImageEdit = null
  if (before) pushImageWorkspaceCommand(label, before)
}

let pendingAssemblyEdit: number[][] | null = null

function captureAssemblyWorkspace(): number[][] {
  return (viewer?.getAssemblyTransforms() ?? []).map((matrix) => matrix.slice())
}

function restoreAssemblyWorkspace(transforms: number[][]): void {
  viewer?.setAssemblyTransforms(transforms.map((matrix) => matrix.slice()))
  viewer?.setAssemblySelection(store.assemblySelectedInstance)
}

function beginAssemblyEdit(): void {
  pendingAssemblyEdit ??= captureAssemblyWorkspace()
}

function commitAssemblyEdit(label = 'Transform part'): void {
  const before = pendingAssemblyEdit
  pendingAssemblyEdit = null
  if (!before) return
  const after = captureAssemblyWorkspace()
  if (JSON.stringify(before) === JSON.stringify(after)) return
  pushHistoryCommand({
    label,
    undo: () => restoreAssemblyWorkspace(before),
    redo: () => restoreAssemblyWorkspace(after),
  })
  syncHistoryFlags()
}

function runAssemblyCommand(label: string, action: () => void): void {
  beginAssemblyEdit()
  action()
  commitAssemblyEdit(label)
}

// ------------------------------------------------------------------ painting

function onStrokeStart(): void {
  strokeDiffs = []
}

function paintTrianglesWithState(meshIndex: number, tris: number[], target: PaintState | null): void {
  if (store.paintLayerLocked || !store.paintLayerVisible || meshPaintLocked(meshIndex)) return
  const changed: number[] = []
  for (const tri of tris) {
    const current = effectiveState(meshIndex, tri)
    if (statesEqual(current, target)) continue
    strokeDiffs.push({ meshIndex, tri, before: current, after: target })
    setEdit(meshIndex, tri, target)
    changed.push(tri)
  }
  if (changed.length > 0) viewer?.setTrianglesColor(meshIndex, changed, hexForState(target))
}

function onPaintTriangles(meshIndex: number, tris: number[]): void {
  const target: PaintState | null =
    store.tool === 'eraser' ? { kind: 'whole', slot: porcaBridge.base(meshIndex) } : { kind: 'whole', slot: store.activeSlot }
  paintTrianglesWithState(meshIndex, tris, target)
}

function onPaintStates(meshIndex: number, updates: { tri: number; state: PaintState | null }[]): void {
  if (store.paintLayerLocked || !store.paintLayerVisible || meshPaintLocked(meshIndex)) return
  const changed: number[] = []
  for (const { tri, state: incoming } of updates) {
    const state = porcaBridge.resolveBase(meshIndex, incoming)
    const current = effectiveState(meshIndex, tri)
    if (statesEqual(current, state)) continue
    strokeDiffs.push({ meshIndex, tri, before: current, after: state })
    setEdit(meshIndex, tri, state)
    changed.push(tri)
  }
  if (changed.length > 0) viewer?.setTrianglesColor(meshIndex, changed, '')
}

function onStrokeEnd(): void {
  // Adaptive strokes may touch one source facet across many stamps. Preserve
  // first before-state and final after-state so undo remains one exact step.
  const consolidated = new Map<string, PaintDiff>()
  for (const diff of strokeDiffs) {
    const key = `${diff.meshIndex}:${diff.tri}`
    const existing = consolidated.get(key)
    if (existing) existing.after = diff.after
    else consolidated.set(key, { ...diff })
  }
  pushPaintCommand(
    'Paint stroke',
    [...consolidated.values()].filter((diff) => !statesEqual(diff.before, diff.after))
  )
  strokeDiffs = []
}

/** Tool the eyedropper hands control back to once it has sampled. */
let lastPaintTool: Tool = 'brush'

function onPickColor(meshIndex: number, tri: number, adaptiveSlot?: number): void {
  if (adaptiveSlot !== undefined) {
    if (adaptiveSlot < 1 || adaptiveSlot > store.palette.length) return
    store.activeSlot = adaptiveSlot
    store.tool = lastPaintTool
    return
  }
  const state = effectiveState(meshIndex, tri)
  // Unpainted or legacy subdivided triangles carry no slot — stay in picker.
  if (state === null || state.kind !== 'whole') return
  if (state.slot < 1 || state.slot > store.palette.length) return
  store.activeSlot = state.slot
  store.tool = lastPaintTool
}

function applyDiffs(diffs: PaintDiff[], direction: 'before' | 'after'): void {
  for (const diff of diffs) {
    const state = direction === 'before' ? diff.before : diff.after
    setEdit(diff.meshIndex, diff.tri, state)
    viewer?.setTrianglesColor(diff.meshIndex, [diff.tri], hexForState(state))
  }
}

function undo(): void {
  if (history.undo()) markDocumentDirty()
  syncHistoryFlags()
  scheduleToolCostEstimate()
}

function redo(): void {
  if (history.redo()) markDocumentDirty()
  syncHistoryFlags()
  scheduleToolCostEstimate()
}

// ------------------------------------------------------------------- loading

async function openFile(file: File): Promise<void> {
  if (store.busy || recoveryChecking.value) return
  const generation = ++documentLoadGeneration
  store.error = null
  store.busy = true
  store.busyMessage = `Loading ${file.name}…`
  await new Promise((resolve) => setTimeout(resolve, 30)) // let the overlay paint
  try {
    const parsed = await parseModelFile(file)
    if (generation !== documentLoadGeneration) return
    adoptDocument(parsed)
  } catch (err) {
    store.error = err instanceof Error ? err.message : 'Failed to load file'
  } finally {
    if (generation === documentLoadGeneration) store.busy = false
  }
}

async function tryExample(): Promise<void> {
  if (store.busy || recoveryChecking.value) return
  await requestDestructiveAction(async () => {
    adoptDocument(exampleCup())
    store.mode = 'paint'
  })
}

async function restoreDraft(): Promise<void> {
  const draft = recoveryDraft.value
  if (!draft) return
  await openFile(new File([draft.project], paintMeshProjectFileName(draft.fileName), { type: 'model/3mf' }))
  if (!store.error) {
    store.documentDirty = true
    recoveryNotice.value = 'Your work is restored. Save project to keep a file.'
  }
}

async function discardDraft(): Promise<void> {
  try {
    await draftStorage.remove()
    recoveryDraft.value = null
    recoveryNotice.value = ''
  } catch {
    recoveryNotice.value = 'Could not remove the recovery copy. Try again.'
  }
}

async function requestDestructiveAction(action: () => Promise<void>): Promise<void> {
  if (!doc || !store.documentDirty) {
    await action()
    return
  }
  if (unsavedChangesOpen.value) return
  pendingDestructiveAction = action
  unsavedChangesOpen.value = true
}

async function resolveUnsavedChanges(action: 'save' | 'discard' | 'cancel'): Promise<void> {
  const pending = pendingDestructiveAction
  if (action === 'cancel' || !pending) {
    pendingDestructiveAction = null
    unsavedChangesOpen.value = false
    return
  }
  if (action === 'save' && !(await saveProject())) return
  pendingDestructiveAction = null
  unsavedChangesOpen.value = false
  await pending()
}

function rawForPaintState(state: PaintState | null): string | null {
  if (state === null) return null
  if (state.kind === 'whole') return encodeWholeTriangle(state.slot)
  return state.kind === 'adaptive' ? encodeAdaptivePaint(state.tree) : state.raw
}

async function addFileToScene(file: File): Promise<void> {
  if (!doc) {
    await openFile(file)
    return
  }
  if (store.busy) return
  const generation = ++documentLoadGeneration
  store.error = null
  store.busy = true
  store.busyMessage = `Adding ${file.name}…`
  await new Promise((resolve) => setTimeout(resolve, 30))
  try {
    const incoming = await parseModelFile(file)
    if (generation !== documentLoadGeneration || !doc) return
    const targetPlateIndex = store.activePlate
    const merged = addDocumentToScene(
      doc,
      incoming,
      (meshIndex, triangleIndex) => rawForPaintState(effectiveState(meshIndex, triangleIndex)),
      targetPlateIndex
    )
    adoptDocument(merged, true)
    selectPlate(targetPlateIndex)
  } catch (err) {
    store.error = err instanceof Error ? err.message : 'Failed to add model'
  } finally {
    if (generation === documentLoadGeneration) store.busy = false
  }
}

async function importFileBatch(
  layout: BatchLayoutMode,
  scope: 'add' | 'replace'
): Promise<void> {
  const files = pendingMultiSceneFiles.value
  if (files.length < 2) return
  if (store.busy) return
  const generation = ++documentLoadGeneration
  pendingMultiSceneFiles.value = []
  store.error = null
  store.busy = true
  store.busyMessage = `Arranging ${files.length} models…`
  await new Promise((resolve) => setTimeout(resolve, 30))
  try {
    const incoming = await Promise.all(files.map((file) => parseModelFile(file)))
    if (generation !== documentLoadGeneration) return
    const keepCurrent = scope === 'add' ? doc : null
    const targetPlateIndex = keepCurrent ? store.activePlate : 0
    const result = importDocumentBatch(
      keepCurrent,
      incoming,
      keepCurrent
        ? (meshIndex, triangleIndex) => rawForPaintState(effectiveState(meshIndex, triangleIndex))
        : null,
      targetPlateIndex,
      layout
    )
    adoptDocument(result.document, scope === 'add')
    selectPlate(targetPlateIndex)
    store.layoutView = layout === 'assembly' ? 'assembly' : 'print'
    store.mode = layout === 'assembly' ? 'assemble' : 'orbit'
    store.assemblySelectedInstance = layout === 'assembly'
      ? result.addedInstanceIndices[0] ?? null
      : null
    viewer?.setLayoutView(store.layoutView)
    syncAssemblyState()
    const images = pendingBatchImageFiles
    pendingBatchImageFiles = []
    if (images.length > 0) await enqueueImageFiles(images)
  } catch (err) {
    store.error = err instanceof Error ? err.message : 'Failed to import dropped models'
  } finally {
    pendingBatchImageFiles = []
    if (generation === documentLoadGeneration) store.busy = false
  }
}

function cancelFileBatch(): void {
  pendingMultiSceneFiles.value = []
  pendingBatchImageFiles = []
}

function showNextSceneImport(): void {
  if (pendingSceneFile.value || queuedSceneFiles.length === 0) return
  pendingSceneFile.value = queuedSceneFiles.shift() ?? null
}

function queueSceneImports(files: File[]): void {
  queuedSceneFiles.push(...files)
  showNextSceneImport()
}

async function resolveSceneImport(action: 'add' | 'replace' | 'cancel'): Promise<void> {
  const file = pendingSceneFile.value
  if (!file) return
  pendingSceneFile.value = null
  if (action === 'add') await addFileToScene(file)
  else if (action === 'replace') await requestDestructiveAction(() => openFile(file))
  showNextSceneImport()
}

function restoreEmbeddedProject(next: Document3MF): void {
  for (const url of allImageUrls) URL.revokeObjectURL(url)
  allImageUrls.clear()
  const project = next.paintMeshProject
  const importedPalette = next.sourceFilaments?.length
    ? next.sourceFilaments.map((slot) => ({ ...slot }))
    : createDefaultFilamentPalette()
  if (!project) {
    store.palette.splice(0, store.palette.length, ...importedPalette)
    store.activeSlot = Math.min(store.activeSlot, store.palette.length)
    store.imageOverlays.splice(0)
    store.imageLayerSets.splice(0)
    store.activeImageOverlayId = null
    store.activeImageLayerSetId = null
    nextImageOverlayId = 1
    nextImageLayerSetId = 1
    store.paintLayerName = 'Paint'
    store.paintLayerVisible = true
    store.paintLayerLocked = false
    store.paintLockedInstances = []
    store.assemblyPoses.splice(0)
    store.activeAssemblyPoseId = null
    store.paintDepthMode = 'through'
    store.paintDepthWalls = 1
    store.paintDepthMm = 0.4
    return
  }

  store.paintLayerName = project.paintLayer?.name || 'Paint'
  store.paintLayerVisible = project.paintLayer?.visible !== false
  store.paintLayerLocked = project.paintLayer?.locked === true
  store.paintLockedInstances = project.paintLockedInstances?.slice() ?? []
  store.assemblyPoses.splice(0, store.assemblyPoses.length, ...(project.assemblyPoses ?? []).map((pose) => ({
    ...pose,
    transforms: pose.transforms.map((matrix) => matrix.slice()),
  })))
  store.activeAssemblyPoseId = project.activeAssemblyPoseId ?? null
  nextAssemblyPoseId = Math.max(0, ...store.assemblyPoses.map((pose) => pose.id)) + 1
  store.paintDepthMode = project.paintDepth?.mode ?? 'through'
  store.paintDepthWalls = project.paintDepth?.walls ?? 1
  store.paintDepthMm = project.paintDepth?.millimeters ?? 0.4

  const savedPalette = project.palette.length > 0 && project.palette.length <= 16
    ? project.palette
    : importedPalette
  store.palette.splice(0, store.palette.length, ...savedPalette.map((slot, index) => ({
      color: typeof slot.color === 'string' ? slot.color : EXTRA_SLOT_COLORS[index % EXTRA_SLOT_COLORS.length],
      label: typeof slot.label === 'string' ? slot.label : 'Generic PLA',
    })))
  store.activeSlot = Math.min(store.activeSlot, store.palette.length)
  const layerSets = project.imageLayerSets
    .filter((set) => Number.isInteger(set.id))
    .map((set) => ({ id: set.id, name: String(set.name || `Image set ${set.id}`), visible: set.visible !== false }))
  const overlays: ImageOverlay[] = []
  for (const saved of project.imageOverlays) {
    const bytes = next.archive.get(saved.assetPath)
    if (!bytes || bytes.byteLength > MAX_IMAGE_FILE_BYTES || !Number.isInteger(saved.id)) continue
    const mimeType = saved.mimeType || 'application/octet-stream'
    const isSvg = saved.kind === 'svg' || saved.kind === 'text' || mimeType === 'image/svg+xml'
    const vectorSource = isSvg
      ? sanitizeSvgSource(new TextDecoder().decode(bytes))
      : saved.vectorSource
    const asset = isSvg
      ? new Blob([vectorSource!], { type: 'image/svg+xml' })
      : new Blob([bytes as unknown as BlobPart], { type: mimeType })
    const url = URL.createObjectURL(asset)
    allImageUrls.add(url)
    overlays.push({ ...saved, locked: saved.locked === true, mimeType, vectorSource, url })
  }
  store.imageLayerSets.splice(0, store.imageLayerSets.length, ...layerSets)
  store.imageOverlays.splice(0, store.imageOverlays.length, ...overlays)
  nextImageLayerSetId = Math.max(0, ...layerSets.map((set) => set.id)) + 1
  nextImageOverlayId = Math.max(0, ...overlays.map((overlay) => overlay.id)) + 1
  const active = overlays.at(-1)
  store.activeImageOverlayId = active?.id ?? null
  store.activeImageLayerSetId = active?.setId ?? layerSets.at(-1)?.id ?? null
}

function adoptDocument(next: Document3MF, preserveWorkspace = false): void {
  const previousDirtySuppression = suppressDirtyTracking
  suppressDirtyTracking = true
  try {
    next = isolateSharedInstanceMeshes(next).document
    const preservedTransforms = preserveWorkspace ? viewer?.getAssemblyTransforms() ?? [] : []
    const project = preserveWorkspace ? null : next.paintMeshProject
    const layoutView = preserveWorkspace ? store.layoutView : project?.layoutView ?? 'print'
    const lockedInstances = preserveWorkspace
      ? store.assemblyLockedInstances.slice()
      : project?.lockedInstances.slice() ?? []
    const paintLockedInstances = preserveWorkspace
      ? store.paintLockedInstances.slice()
      : project?.paintLockedInstances?.slice() ?? []
    const assemblyGuides = preserveWorkspace ? store.assemblyGuides : project?.assemblyGuides !== false
    const assemblyGuideSnap = preserveWorkspace ? store.assemblyGuideSnap : project?.assemblyGuideSnap !== false
    const assemblyRegistrationMarks = preserveWorkspace
      ? store.assemblyRegistrationMarks
      : project?.assemblyRegistrationMarks === true
    const workspaceMode = preserveWorkspace ? store.mode : layoutView === 'assembly' ? 'paint' : 'orbit'
    if (!preserveWorkspace) restoreEmbeddedProject(next)

    doc = next
    paintDocument = new PaintDocumentEdits(next)
    strokeDiffs = []
    pendingImageEdit = null
    pendingAssemblyEdit = null
    history.clear()
    syncHistoryFlags()

    // Grow the palette to cover every filament the file already references.
    while (store.palette.length < Math.min(paintDocument.summary.maxSlot, 32)) {
      store.palette.push({
        color: EXTRA_SLOT_COLORS[store.palette.length % EXTRA_SLOT_COLORS.length],
        label: 'Generic PLA',
      })
    }

    store.fileName = next.fileName
    store.triangleCount = paintDocument.summary.triangleCount
    store.subdividedCount = paintDocument.summary.subdividedCount
    store.plateLabels = next.plates.map((plate, i) => plate.name || `Plate ${i + 1}`)
    store.activePlate = 0
    store.layoutView = layoutView
    store.mode = workspaceMode
    store.assemblySelectedInstance = null
    store.assemblyLockedInstances = lockedInstances.filter((index) => index < next.instances.length)
    store.paintLockedInstances = paintLockedInstances.filter((index) => index < next.instances.length)
    store.assemblyGuides = assemblyGuides
    store.assemblyGuideSnap = assemblyGuideSnap
    store.assemblyRegistrationMarks = assemblyRegistrationMarks
    syncPlateInstances(0)

    viewer?.setDocument(next, displayColorFor)
    viewer?.setAssemblyTransforms(project?.assemblyTransforms ?? preservedTransforms)
    viewer?.setLayoutView(layoutView)
    syncImageLayers()
    syncAssemblyState()
    store.documentDirty = preserveWorkspace
    recoveryDraft.value = null
    recoveryNotice.value = ''
    recovery.changed()
    scheduleToolCostEstimate()
  } finally {
    suppressDirtyTracking = previousDirtySuppression
  }
}

function syncPlateInstances(plateIndex: number): void {
  if (!doc) {
    store.instanceOptions = []
    store.activeInstance = 'all'
    return
  }
  const indices = doc.plates[plateIndex]?.instanceIndices ?? []
  store.instanceOptions = indices.map((index) => ({
    index,
    label: doc!.instances[index]?.label || `Object ${index + 1}`,
  }))
  store.activeInstance = 'all'
  store.assemblySelectedInstance = null
}

function selectPlate(index: number): void {
  if (!doc || doc.plates.length === 0) return
  const next = Math.max(0, Math.min(Math.trunc(index), doc.plates.length - 1))
  store.activePlate = next
  syncPlateInstances(next)
  viewer?.setActivePlate(next)
}

// -------------------------------------------------------------- mesh actions

/** Hard ceiling: quadrupling past this makes iPads chug. */
const MAX_SUBDIVIDE_TRIS = 2_000_000
const DEFAULT_REDUCTION_SHARP_ANGLE_DEG = 120

function openMeshReducer(): void {
  if (!doc) return
  meshReduceNotice.value = null
  meshReduceParts.value = doc.meshes.map((mesh, meshIndex) => {
    const instances = doc!.instances.filter((instance) => instance.mesh === mesh)
    let painted = false
    for (let tri = 0; tri < mesh.indices.length / 3; tri++) {
      if (effectiveState(meshIndex, tri) !== null) {
        painted = true
        break
      }
    }
    return {
      meshIndex,
      label: mesh.name || instances[0]?.label || `Part ${meshIndex + 1}`,
      triangles: mesh.indices.length / 3,
      instanceCount: instances.length,
      painted,
    }
  })

  const selectedInstance =
    store.assemblySelectedInstance ?? (typeof store.activeInstance === 'number' ? store.activeInstance : null)
  const selectedMesh = selectedInstance === null
    ? -1
    : doc.meshes.indexOf(doc.instances[selectedInstance]?.mesh)
  meshReduceInitialIndex.value = selectedMesh >= 0
    ? selectedMesh
    : meshReduceParts.value.reduce(
        (best, part) => part.triangles > (meshReduceParts.value[best]?.triangles ?? -1) ? part.meshIndex : best,
        meshReduceParts.value[0]?.meshIndex ?? 0
      )
  meshReduceOpen.value = true
}

async function reduceMesh(request: { meshIndex: number; targetRatio: number; toleranceMm: number }): Promise<void> {
  if (!doc) return
  const current = doc
  const originalTriangles = current.meshes[request.meshIndex]?.indices.length / 3
  if (!originalTriangles) return
  store.busy = true
  store.busyMessage = `Reducing ${originalTriangles.toLocaleString()} triangles…`
  store.error = null
  await new Promise((resolve) => setTimeout(resolve, 30))
  try {
    const { reduceDocument } = await import('./core/mesh/reduce.ts')
    const reduced = await reduceDocument(
      current,
      request.meshIndex,
      {
        targetRatio: request.targetRatio,
        toleranceMm: request.toleranceMm,
        sharpAngleDeg: DEFAULT_REDUCTION_SHARP_ANGLE_DEG,
      },
      (meshIndex, tri) => rawForPaintState(effectiveState(meshIndex, tri))
    )
    if (reduced.result.triangleCount >= reduced.result.originalTriangleCount) {
      throw new Error('Reducer could not simplify your model at this shape tolerance')
    }
    meshReduceOpen.value = false
    adoptDocument(reduced.document, true)
    const removedPercent = Math.round(
      (1 - reduced.result.triangleCount / reduced.result.originalTriangleCount) * 100
    )
    meshReduceNotice.value =
      `Reduced ${reduced.result.originalTriangleCount.toLocaleString()} → ` +
      `${reduced.result.triangleCount.toLocaleString()} triangles (${removedPercent}% fewer, ` +
      `${reduced.result.actualErrorMm.toFixed(3)}mm max deviation).`
  } catch (error) {
    store.error = error instanceof Error ? error.message : 'Could not simplify the model'
  } finally {
    store.busy = false
  }
}

async function subdivide(): Promise<void> {
  if (!doc || store.subdividedCount > 0 || store.triangleCount * 4 > MAX_SUBDIVIDE_TRIS) return
  store.busy = true
  store.busyMessage = 'Subdividing mesh…'
  await new Promise((resolve) => setTimeout(resolve, 30)) // let the overlay paint
  try {
    const next = subdivideDocument(doc, (meshIndex, tri) => {
      const state = effectiveState(meshIndex, tri)
      if (state === null) return null
      if (state.kind === 'whole') return encodeWholeTriangle(state.slot)
      return state.kind === 'adaptive' ? encodeAdaptivePaint(state.tree) : state.raw
    })
    adoptDocument(next, true)
  } catch (err) {
    store.error = err instanceof Error ? err.message : 'Subdivision failed'
  } finally {
    store.busy = false
  }
}

function clearAllPaint(): void {
  if (!doc || store.paintLayerLocked) return
  const diffs: PaintDiff[] = []
  doc.meshes.forEach((_, meshIndex) => {
    if (meshPaintLocked(meshIndex)) return
    const changed: number[] = []
    for (let t = 0; t < (paintDocument?.triangleCount(meshIndex) ?? 0); t++) {
      const current = effectiveState(meshIndex, t)
      if (current === null) continue
      diffs.push({ meshIndex, tri: t, before: current, after: null })
      setEdit(meshIndex, t, null)
      changed.push(t)
    }
    if (changed.length > 0) viewer?.setTrianglesColor(meshIndex, changed, firstFilamentColor())
  })
  if (diffs.length === 0) return
  pushPaintCommand('Clear paint', diffs)
}

/** Merge tiny same-color islands into color sharing most of their boundary. */
function gapFill(): void {
  if (!viewer) return
  const replacements = viewer.gapFill(store.gapAreaMm2).map((patch) => ({
    ...patch,
    target: effectiveState(patch.meshIndex, patch.neighborTri),
  }))
  onStrokeStart()
  for (const { meshIndex, tris, target } of replacements) {
    paintTrianglesWithState(meshIndex, tris, target)
  }
  onStrokeEnd()
}

/** Repaint every triangle currently on slot `from` onto slot `to` — one undo step. */
function replaceSlot(from: number, to: number): void {
  if (!doc || from === to || store.paintLayerLocked) return
  const target: PaintState = { kind: 'whole', slot: to }
  const diffs: PaintDiff[] = []
  doc.meshes.forEach((_, meshIndex) => {
    if (meshPaintLocked(meshIndex)) return
    const changed: number[] = []
    for (let t = 0; t < (paintDocument?.triangleCount(meshIndex) ?? 0); t++) {
      const current = effectiveState(meshIndex, t)
      if (current === null || current.kind === 'subdivided') continue
      let after: PaintState | null = current
      if (current.kind === 'whole') {
        if (current.slot !== from) continue
        after = target
      } else {
        const tree = mapAdaptiveSlots(current.tree, (slot) => (slot === from ? to : slot))
        after = stateFromPaintNode(tree)
        if (statesEqual(current, after)) continue
      }
      diffs.push({ meshIndex, tri: t, before: current, after })
      setEdit(meshIndex, t, after)
      changed.push(t)
    }
    if (changed.length > 0) viewer?.setTrianglesColor(meshIndex, changed, hexForState(target))
  })
  if (diffs.length === 0) return
  pushPaintCommand('Remap filament', diffs)
}

function selectObject(instanceIndex: number | 'all'): void {
  store.activeInstance = instanceIndex
  if (store.mode !== 'assemble') return
  store.assemblySelectedInstance = instanceIndex === 'all' ? null : instanceIndex
  viewer?.setAssemblySelection(store.assemblySelectedInstance)
}

function toggleObjectPaintLock(instanceIndex: number): void {
  if (!doc?.instances[instanceIndex]) return
  const before = store.paintLockedInstances.slice()
  const after = before.includes(instanceIndex)
    ? before.filter((index) => index !== instanceIndex)
    : [...before, instanceIndex]
  store.paintLockedInstances = after
  viewer?.invalidatePaintPreview()
  pushHistoryCommand({
    label: after.includes(instanceIndex) ? 'Protect object paint' : 'Allow object paint',
    undo: () => {
      store.paintLockedInstances = before.slice()
      viewer?.invalidatePaintPreview()
    },
    redo: () => {
      store.paintLockedInstances = after.slice()
      viewer?.invalidatePaintPreview()
    },
  })
  syncHistoryFlags()
}

function applyObjectPaintPlan(meshIndex: number, plan: ObjectPaintPlan, label: string): void {
  const diffs: PaintDiff[] = plan.changes.map((change) => ({ meshIndex, ...change }))
  for (const change of plan.changes) setEdit(meshIndex, change.tri, change.after)
  if (plan.changes.length > 0) {
    viewer?.setTrianglesColor(meshIndex, plan.changes.map((change) => change.tri), '')
    pushPaintCommand(label, diffs)
  }
  if (plan.skippedOpaque > 0) {
    store.error = `${plan.skippedOpaque.toLocaleString()} imported fine-paint facet${plan.skippedOpaque === 1 ? '' : 's'} could not be remapped. Set entire object color to replace them.`
  }
}

function assignObjectColor(instanceIndex: number, slot: number): void {
  if (!paintDocument || store.paintLayerLocked || store.paintLockedInstances.includes(instanceIndex)) return
  if (!Number.isInteger(slot) || slot < 1 || slot > store.palette.length) return
  const meshIndex = meshIndexForInstance(instanceIndex)
  if (meshIndex < 0) return
  store.error = null
  store.activeSlot = slot
  applyObjectPaintPlan(
    meshIndex,
    planWholeObjectColor(paintDocument.triangleCount(meshIndex), (tri) => effectiveState(meshIndex, tri), slot),
    'Set object filament'
  )
}

function remapObjectColor(instanceIndex: number, from: number, to: number): void {
  if (!paintDocument || from === to || store.paintLayerLocked || store.paintLockedInstances.includes(instanceIndex)) return
  if (![from, to].every((slot) => Number.isInteger(slot) && slot >= 1 && slot <= store.palette.length)) return
  const meshIndex = meshIndexForInstance(instanceIndex)
  if (meshIndex < 0) return
  store.error = null
  applyObjectPaintPlan(
    meshIndex,
    planObjectColorRemap(paintDocument.triangleCount(meshIndex), (tri) => effectiveState(meshIndex, tri), from, to),
    'Remap object filament'
  )
}

function remapAllObjectColors(targets: Record<number, number>): void {
  if (!doc || !paintDocument || store.paintLayerLocked) return
  const mapping = new Map<number, number>()
  for (const [sourceValue, target] of Object.entries(targets)) {
    const source = Number(sourceValue)
    if (
      !Number.isInteger(source) || source < 1 || source > store.palette.length ||
      !Number.isInteger(target) || target < 1 || target > store.palette.length ||
      source === target
    ) continue
    mapping.set(source, target)
  }
  if (mapping.size === 0) return

  store.error = null
  const diffs: PaintDiff[] = []
  let skippedOpaque = 0
  const visitedMeshes = new Set<number>()
  for (const option of store.instanceOptions) {
    if (store.paintLockedInstances.includes(option.index)) continue
    const meshIndex = meshIndexForInstance(option.index)
    if (meshIndex < 0 || visitedMeshes.has(meshIndex)) continue
    visitedMeshes.add(meshIndex)
    const plan = planObjectColorMap(
      paintDocument.triangleCount(meshIndex),
      (tri) => effectiveState(meshIndex, tri),
      mapping
    )
    skippedOpaque += plan.skippedOpaque
    for (const change of plan.changes) {
      diffs.push({ meshIndex, ...change })
      setEdit(meshIndex, change.tri, change.after)
    }
    if (plan.changes.length > 0) {
      viewer?.setTrianglesColor(meshIndex, plan.changes.map((change) => change.tri), '')
    }
  }
  pushPaintCommand('Remap all object filaments', diffs)
  if (skippedOpaque > 0) {
    store.error = `${skippedOpaque.toLocaleString()} imported fine-paint facet${skippedOpaque === 1 ? '' : 's'} could not be remapped.`
  }
}

function removeLastPaletteSlot(): boolean {
  if (store.palette.length <= 1) return false
  const slot = store.palette.length
  if (doc) {
    for (let meshIndex = 0; meshIndex < doc.meshes.length; meshIndex++) {
      for (let triangleIndex = 0; triangleIndex < (paintDocument?.triangleCount(meshIndex) ?? 0); triangleIndex++) {
        const state = effectiveState(meshIndex, triangleIndex)
        const referenced =
          state?.kind === 'whole'
            ? state.slot === slot
            : state?.kind === 'adaptive'
              ? maxAdaptiveSlot(state.tree) === slot
              : state?.kind === 'subdivided'
        if (referenced) {
          store.error = state?.kind === 'subdivided'
            ? 'Cannot remove a filament while imported split-facet paint is present.'
            : `Filament ${slot} is still used. Replace it before removing the slot.`
          return false
        }
      }
    }
  }
  const before = store.palette.map((entry) => ({ ...entry }))
  store.palette.pop()
  pushPaletteCommand('Remove filament', before)
  return true
}

function restorePalette(snapshot: readonly FilamentSlot[]): void {
  store.palette.splice(0, store.palette.length, ...snapshot.map((slot) => ({ ...slot })))
  store.activeSlot = Math.min(store.activeSlot, store.palette.length)
  viewer?.refreshAllColors(displayColorFor)
}

function pushPaletteCommand(label: string, before: FilamentSlot[]): void {
  const after = store.palette.map((slot) => ({ ...slot }))
  if (JSON.stringify(before) === JSON.stringify(after)) return
  pushHistoryCommand({
    label,
    undo: () => restorePalette(before),
    redo: () => restorePalette(after),
  })
  syncHistoryFlags()
}

function addPaletteSlot(color: string): void {
  if (store.palette.length >= MAX_SLOTS) return
  const before = store.palette.map((slot) => ({ ...slot }))
  store.palette.push({ color, label: 'Generic PLA' })
  pushPaletteCommand('Add filament', before)
}

function commitPaletteSlotEdit(label: string, before: FilamentSlot[]): void {
  pushPaletteCommand(label, before)
}

/** Preview-only tint: null restores the real colors, no history involved. */
function isolateSlot(slot: number | null): void {
  if (slot === null) {
    viewer?.refreshAllColors(displayColorFor)
    return
  }
  viewer?.refreshAllColors((meshIndex, tri) => {
    const state = effectiveState(meshIndex, tri)
    if (state === null || state.kind !== 'whole' || state.slot !== slot) return ISOLATE_DIM_COLOR
    return hexForState(state)
  })
}

// -------------------------------------------------------------- smart detect

const smartOpen = ref(false)
let smartPreviewShown = false

function activePaintColor(): string {
  return store.palette[store.activeSlot - 1]?.color ?? '#ffffff'
}

/** AO is computed lazily on first crevice use — show the overlay for it. */
async function withAoOverlay<T>(kind: SmartKind, run: () => T): Promise<T> {
  if (kind !== 'crevice' || !viewer || viewer.hasAo()) return run()
  store.busy = true
  store.busyMessage = 'Analyzing surface occlusion…'
  await new Promise((resolve) => setTimeout(resolve, 30))
  try {
    return run()
  } finally {
    store.busy = false
  }
}

async function smartPreview(kind: SmartKind, threshold: number): Promise<void> {
  if (!viewer) return
  const selection = await withAoOverlay(kind, () => viewer!.smartSelect(kind, threshold))
  viewer.refreshAllColors(displayColorFor)
  const hex = activePaintColor()
  for (const { meshIndex, tris } of selection) viewer.setTrianglesColor(meshIndex, tris, hex)
  smartPreviewShown = true
}

async function smartApply(kind: SmartKind, threshold: number): Promise<void> {
  if (!viewer) return
  const selection = await withAoOverlay(kind, () => viewer!.smartSelect(kind, threshold))
  onStrokeStart()
  for (const { meshIndex, tris } of selection) onPaintTriangles(meshIndex, tris)
  onStrokeEnd()
  viewer.refreshAllColors(displayColorFor) // clears any preview tint outside the selection
  smartPreviewShown = false
}

function smartClose(): void {
  smartOpen.value = false
  if (smartPreviewShown) {
    viewer?.refreshAllColors(displayColorFor)
    smartPreviewShown = false
  }
}

// ------------------------------------------------------------------- export

function editsByMeshRecord(
  respectLayerVisibility = false
): Map<Document3MF['meshes'][number], Map<number, PaintState | null>> {
  return paintDocument?.editsByMeshRecord(!respectLayerVisibility || store.paintLayerVisible) ?? new Map()
}

const MAX_EXPORT_IMAGE_DIMENSION = 2048
const MAX_IMPORT_PALETTE_DIMENSION = 512

async function decodeImageUrl(url: string, name: string): Promise<HTMLImageElement> {
  return new Promise<HTMLImageElement>((resolve, reject) => {
    const candidate = new Image()
    candidate.onload = () => resolve(candidate)
    candidate.onerror = () => reject(new Error(`Could not decode image layer: ${name}`))
    candidate.src = url
  })
}

function rasterizeDecodedImage(
  image: HTMLImageElement,
  maxDimension: number,
  name: string
): RasterImage {
  const naturalWidth = Math.max(image.naturalWidth, 1)
  const naturalHeight = Math.max(image.naturalHeight, 1)
  const scale = Math.min(1, maxDimension / Math.max(naturalWidth, naturalHeight))
  const width = Math.max(1, Math.round(naturalWidth * scale))
  const height = Math.max(1, Math.round(naturalHeight * scale))
  const canvas = document.createElement('canvas')
  canvas.width = width
  canvas.height = height
  const context = canvas.getContext('2d', { willReadFrequently: true })
  if (!context) throw new Error(`Could not rasterize image layer: ${name}`)
  context.clearRect(0, 0, width, height)
  context.drawImage(image, 0, 0, width, height)
  return { width, height, data: context.getImageData(0, 0, width, height).data }
}

async function rasterizeImageLayer(overlay: ImageOverlay): Promise<RasterImage> {
  const image = await decodeImageUrl(overlay.url, overlay.name)
  return rasterizeDecodedImage(image, MAX_EXPORT_IMAGE_DIMENSION, overlay.name)
}

async function exportEditsByMeshRecord(): Promise<
  Map<Document3MF['meshes'][number], Map<number, PaintState | null>>
> {
  const byRecord = editsByMeshRecord(true)
  if (!doc || !viewer || store.imageOverlays.length === 0) return byRecord

  const ordered = applyImageSetVisibility(
    orderImageLayers(store.imageOverlays, store.imageLayerSets),
    store.imageLayerSets
  ).filter((overlay) => overlay.visible)
  if (ordered.length === 0) return byRecord

  store.busyMessage = 'Preparing your artwork for printing…'
  const layers: ProjectedRasterLayer[] = await Promise.all(ordered.map(async (overlay) => ({
    ...overlay,
    image: await rasterizeImageLayer(overlay),
  })))
  store.busyMessage = 'Checking where your artwork is visible…'
  const imageVisible = viewer.prepareImageBakeVisibility()
  const { bakeProjectedImagePaint, DEFAULT_IMAGE_TARGET_EDGE_MM } = await import('./core/image/bake.ts')
  const baked = await bakeProjectedImagePaint({
    meshes: doc.meshes.map((mesh, meshIndex) => ({
      meshIndex,
      positions: mesh.positions,
      indices: mesh.indices,
    })),
    instances: viewer.getImageBakeInstances().filter(
      (instance) => !store.paintLockedInstances.includes(instance.instanceIndex)
    ),
    layers,
    palette: store.palette.map((slot) => slot.color),
    baseState: (meshIndex, triangleIndex) =>
      store.paintLayerVisible ? effectiveState(meshIndex, triangleIndex) : null,
    isVisible: imageVisible,
    targetEdgeMm: DEFAULT_IMAGE_TARGET_EDGE_MM,
    maxDepth: 8,
    onProgress: (completed, total) => {
      const percent = total > 0 ? Math.round((completed / total) * 100) : 100
      store.busyMessage = `Preparing your artwork for printing… ${percent}%`
    },
    yieldControl: () => new Promise((resolve) => requestAnimationFrame(() => resolve())),
  })

  for (const [meshIndex, imageEdits] of baked) {
    const record = doc.meshes[meshIndex]
    if (!record) continue
    let merged = byRecord.get(record)
    if (!merged) {
      merged = new Map()
      byRecord.set(record, merged)
    }
    for (const [triangleIndex, state] of imageEdits) merged.set(triangleIndex, state)
  }
  return byRecord
}

function realitySettings() {
  return {
    nozzleMm: 0.4,
    layerHeightMm: 0.2,
    paletteSize: store.palette.length,
    paintDepthMm: exportPaintDepthMm(),
  }
}

async function buildRealityInputs(): Promise<RealityMeshInput[]> {
  if (!doc) return []
  const exported = await exportEditsByMeshRecord()
  const states = doc.meshes.map((mesh, meshIndex) =>
    Array.from({ length: mesh.paintRaw.length }, (_, triangle) => effectiveState(meshIndex, triangle))
  )
  for (const [mesh, meshEdits] of exported) {
    const meshIndex = doc.meshes.indexOf(mesh)
    if (meshIndex < 0) continue
    for (const [triangle, state] of meshEdits) states[meshIndex][triangle] = state
  }
  printRealityStates = states
  const hidden = viewer?.findAssemblyHiddenTriangles((meshIndex, triangle) => {
    const state = states[meshIndex]?.[triangle]
    if (state === null || state === undefined) return false
    return state.kind !== 'whole' || state.slot > 1
  })
  return doc.meshes.map((mesh, meshIndex) => ({
    meshIndex,
    positions: mesh.positions,
    indices: mesh.indices,
    states: states[meshIndex],
    hiddenTriangles: hidden?.get(meshIndex),
  }))
}

async function runPrintReality(): Promise<void> {
  if (!doc) return
  store.error = null
  store.busy = true
  store.busyMessage = 'Simulating slicer paint…'
  try {
    const { analyzePrintReality } = await import('./core/print/reality.ts')
    const inputs = await buildRealityInputs()
    printRealityReport.value = analyzePrintReality(inputs, realitySettings())
    printRealityIssueKeys = new Set(printRealityReport.value.issues.flatMap((issue) =>
      issue.triangles.map((triangle) => `${issue.meshIndex}:${triangle}`)
    ))
    store.printRealityMode = printRealityReport.value.issues.length > 0 ? 'slicer' : 'physical'
    viewer?.refreshAllColors(displayColorFor)
  } catch (error) {
    store.error = error instanceof Error ? error.message : 'Print Reality analysis failed'
  } finally {
    store.busy = false
  }
}

async function makeRealityPrintable(): Promise<void> {
  if (!doc) return
  store.busy = true
  store.busyMessage = 'Preparing your artwork and cleaning small paint patches…'
  try {
    const { makePrintablePaint } = await import('./core/print/reality.ts')
    const inputs = printRealityStates ? doc.meshes.map((mesh, meshIndex) => ({
      meshIndex, positions: mesh.positions, indices: mesh.indices, states: printRealityStates![meshIndex],
    })) : await buildRealityInputs()
    const diffs: PaintDiff[] = []
    for (const input of inputs) {
      if (meshPaintLocked(input.meshIndex)) continue
      const cleaned = makePrintablePaint(input, realitySettings())
      for (let triangle = 0; triangle < input.states.length; triangle++) {
        const before = effectiveState(input.meshIndex, triangle)
        const after = cleaned.has(triangle) ? cleaned.get(triangle)! : input.states[triangle]
        if (statesEqual(before, after)) continue
        diffs.push({ meshIndex: input.meshIndex, tri: triangle, before, after })
        setEdit(input.meshIndex, triangle, after)
      }
    }
    const imageBefore = captureImageWorkspace()
    for (const overlay of store.imageOverlays) overlay.visible = false
    const imageAfter = captureImageWorkspace()
    if (diffs.length > 0 || !imageWorkspaceHistory.snapshotsEqual(imageBefore, imageAfter)) {
      pushHistoryCommand({
        label: 'Make paint printable',
        undo: () => { applyDiffs(diffs, 'before'); restoreImageWorkspace(imageBefore) },
        redo: () => { applyDiffs(diffs, 'after'); restoreImageWorkspace(imageAfter) },
      })
      syncHistoryFlags()
    }
    viewer?.refreshAllColors(displayColorFor)
    await runPrintReality()
    meshReduceNotice.value = 'Your artwork is now painted onto the model and fragile patches are cleaned up. Undo restores your editable artwork.'
  } catch (error) {
    store.error = error instanceof Error ? error.message : 'Printable cleanup failed'
  } finally {
    store.busy = false
  }
}

async function paintMeshProjectFiles(): Promise<Map<string, Uint8Array>> {
  const assets = new Map<string, Uint8Array>()
  for (const overlay of store.imageOverlays) {
    const response = await fetch(overlay.url)
    if (!response.ok) throw new Error(`Could not read image layer: ${overlay.name}`)
    assets.set(overlay.assetPath, new Uint8Array(await response.arrayBuffer()))
  }
  const project: PaintMeshProjectData = {
    version: 1,
    layoutView: store.layoutView,
    assemblyTransforms: viewer?.getAssemblyTransforms() ?? [],
    lockedInstances: store.assemblyLockedInstances.slice(),
    paintLockedInstances: store.paintLockedInstances.slice(),
    assemblyGuides: store.assemblyGuides,
    assemblyGuideSnap: store.assemblyGuideSnap,
    assemblyRegistrationMarks: store.assemblyRegistrationMarks,
    assemblyPoses: store.assemblyPoses.map((pose) => ({
      ...pose,
      transforms: pose.transforms.map((matrix) => matrix.slice()),
    })),
    activeAssemblyPoseId: store.activeAssemblyPoseId,
    paintDepth: {
      mode: store.paintDepthMode,
      walls: store.paintDepthWalls,
      millimeters: store.paintDepthMm,
    },
    palette: store.palette.map((slot) => ({ ...slot })),
    paintLayer: {
      name: store.paintLayerName,
      visible: store.paintLayerVisible,
      locked: store.paintLayerLocked,
    },
    imageLayerSets: store.imageLayerSets.map((set) => ({ ...set })),
    imageOverlays: store.imageOverlays.map(({ url: _url, ...overlay }) => ({ ...overlay })),
  }
  assets.set(PAINTMESH_PROJECT_PATH, encodePaintMeshProject(project))
  return assets
}

async function saveProject(): Promise<boolean> {
  if (!doc || store.busy) return false
  const savingDocument = doc
  store.error = null
  store.busy = true
  store.busyMessage = 'Saving your project…'
  try {
    const overrides = await paintMeshProjectFiles()
    if (doc !== savingDocument) throw new Error('Document changed while project was being saved')
    const bytes = buildPaintedArchive(
      doc,
      editsByMeshRecord(),
      store.palette.map((slot) => slot.color),
      { omitPrefixes: [PAINTMESH_PROJECT_PREFIX], overrides }
    )
    const saved = await saveBinaryFile(bytes, paintMeshProjectFileName(doc.fileName), 'model/3mf', {
      name: 'PaintMesh project',
      extensions: ['3mf'],
    })
    if (saved) store.documentDirty = false
    return saved
  } catch (err) {
    store.error = err instanceof Error ? err.message : 'Project save failed'
    return false
  } finally {
    store.busy = false
  }
}

async function snapshotDraft(): Promise<PaintMeshDraft | null> {
  if (!doc || store.busy) return null
  const current = doc
  const overrides = await paintMeshProjectFiles()
  if (doc !== current) return null
  const bytes = buildPaintedArchive(current, editsByMeshRecord(), store.palette.map(slot => slot.color), {
    omitPrefixes: [PAINTMESH_PROJECT_PREFIX], overrides,
  })
  return {
    version: 1, fileName: current.fileName, savedAt: Date.now(),
    project: new Blob([bytes as unknown as BlobPart], { type: 'model/3mf' }),
  }
}

function openExportPanel(): void {
  if (!doc) return
  store.printRealityOpen = false
  exportPanelOpen.value = true
}

function openPrintPreflight(): void {
  exportPanelOpen.value = false
  if (smartOpen.value) smartClose()
  store.printRealityOpen = true
  if (printRealityReport.value) {
    viewer?.refreshAllColors(displayColorFor)
  } else {
    void runPrintReality()
  }
}

function confirmExport(profile: PrinterExportProfile | null): void {
  exportPanelOpen.value = false
  void exportPainted(profile)
}

function exportPaintDepthMm(): number {
  if (store.paintDepthMode === 'through') return 0
  if (store.paintDepthMode === 'walls') return Math.max(1, store.paintDepthWalls) * 0.4
  if (store.paintDepthMode === 'millimeters') return Math.max(0.1, store.paintDepthMm)
  return 0.4
}

async function exportPainted(printerProfile: PrinterExportProfile | null = null): Promise<void> {
  if (!doc || store.busy || exportInFlight) return
  const exportingDocument = doc
  exportInFlight = true
  store.error = null
  document.dispatchEvent(new CustomEvent('strata-export-started'))
  try {
    store.busy = true
    store.busyMessage = 'Preparing painted 3MF…'
    await new Promise((resolve) => requestAnimationFrame(() => resolve(null)))
    const exportEdits = await exportEditsByMeshRecord()
    if (doc !== exportingDocument) throw new Error('Document changed while export was being prepared')
    const bytes = buildPaintedArchive(
      exportingDocument,
      exportEdits,
      store.palette.map((slot) => slot.color),
      {
        omitPrefixes: [PAINTMESH_PROJECT_PREFIX],
        printerProfile,
        paintDepthMm: exportPaintDepthMm(),
      }
    )
    await saveBinaryFile(bytes, paintedFileName(doc.fileName), 'model/3mf', {
      name: '3MF model',
      extensions: ['3mf'],
    })
    document.dispatchEvent(new CustomEvent('strata-exported', {
      detail: { format: '3mf', file_size_bytes: bytes.byteLength },
    }))
  } catch (err) {
    document.dispatchEvent(new CustomEvent('strata-export-failed'))
    store.error = err instanceof Error ? err.message : 'Export failed'
  } finally {
    store.busy = false
    exportInFlight = false
  }
}

// ------------------------------------------------------------ input plumbing

async function pickFileNow(): Promise<void> {
  fileInput.value?.click()
}

async function pickFile(): Promise<void> {
  await requestDestructiveAction(pickFileNow)
}

async function pickImage(): Promise<void> {
  if (store.busy) return
  imageInput.value?.click()
}

function enqueueImageFiles(files: readonly File[]): Promise<void> {
  const batch = [...files]
  if (batch.length === 0) return imageImportQueue
  const run = async () => {
    for (const file of batch) await addImageFile(file)
  }
  imageImportQueue = imageImportQueue.then(run, run)
  return imageImportQueue
}

/** Decode before adding so broken or unsupported files never create dead layers. */
async function addImageFile(
  file: File,
  metadata: Partial<Pick<ImageOverlay, 'kind' | 'vectorSource' | 'vectorText'>> = {}
): Promise<ImageOverlay | null> {
  if (store.imageOverlays.length >= MAX_COMPOSITED_IMAGE_LAYERS) {
    store.error = `Maximum ${MAX_COMPOSITED_IMAGE_LAYERS} image layers`
    return null
  }
  const targetDocument = doc
  try {
    validateImageFileSize(file.size)
  } catch (err) {
    store.error = err instanceof Error ? err.message : 'Image is too large'
    return null
  }
  const before = captureImageWorkspace()
  if (doc && store.layoutView !== 'assembly') setLayoutView('assembly')
  if (doc) store.mode = 'paint'
  const isSvg = file.type === 'image/svg+xml' || /\.svg$/i.test(file.name)
  let vectorSource: string | undefined
  try {
    vectorSource = isSvg ? sanitizeSvgSource(await file.text()) : undefined
  } catch (err) {
    store.error = err instanceof Error ? err.message : 'Failed to sanitize SVG image'
    return null
  }
  const importedAsset = isSvg
    ? new File([vectorSource!], file.name, { type: 'image/svg+xml' })
    : file
  const url = URL.createObjectURL(importedAsset)
  allImageUrls.add(url)
  try {
    const image = await decodeImageUrl(url, file.name)
    if (doc !== targetDocument) throw new Error('Image import canceled because the document changed')
    validateImageDimensions(image.naturalWidth, image.naturalHeight)
    const setId = ensureImageLayerSet()
    const aspectRatio = image.naturalWidth / Math.max(image.naturalHeight, 1)
    const id = nextImageOverlayId++
    const overlay: ImageOverlay = {
      id,
      name: file.name,
      url,
      assetPath: paintMeshImagePath(id, file.name),
      mimeType: importedAsset.type || 'application/octet-stream',
      visible: true,
      locked: false,
      opacity: 1,
      scale: 1,
      rotationDeg: 0,
      offsetX: 0,
      offsetY: 0,
      repeat: false,
      mirror: false,
      aspectRatio,
      setId,
      projector: viewer?.createImageProjector(aspectRatio) ?? {
        center: { x: 128, y: 128, z: 0 },
        right: { x: 1, y: 0, z: 0 },
        up: { x: 0, y: 0, z: 1 },
        direction: { x: 0, y: 1, z: 0 },
        size: 256,
      },
      mapping: 'planar',
      showDistortion: false,
      surfacePreserveAspect: true,
      ...metadata,
      kind: metadata.kind ?? (isSvg ? 'svg' : 'raster'),
      vectorSource: isSvg ? vectorSource : metadata.vectorSource,
    }
    const remainingSlots = 0 // Porca owns the filament palette; images map to its existing colors.
    if (remainingSlots > 0) {
      const imageColors = extractImageFilamentColors(
        rasterizeDecodedImage(image, MAX_IMPORT_PALETTE_DIMENSION, file.name),
        store.palette.map((slot) => slot.color),
        remainingSlots
      )
      store.palette.push(...imageColors.map((color) => ({ color, label: 'Generic PLA' })))
    }
    store.imageOverlays.push(overlay)
    store.activeImageOverlayId = overlay.id
    store.activeImageLayerSetId = setId
    pushImageWorkspaceCommand('Add image layer', before)
    return overlay
  } catch (err) {
    URL.revokeObjectURL(url)
    allImageUrls.delete(url)
    store.error = err instanceof Error ? err.message : 'Failed to load image'
    return null
  }
}

function openVectorTextEditor(overlayId: number | null = null): void {
  vectorEditingOverlayId.value = overlayId
  vectorDialogOpen.value = true
}

async function applyVectorText(style: VectorTextStyle): Promise<void> {
  const svg = buildTextDecalSvg(style, firstFilamentColor())
  const editing = store.imageOverlays.find((overlay) => overlay.id === vectorEditingOverlayId.value)
  if (editing) {
    const before = captureImageWorkspace()
    const url = URL.createObjectURL(new Blob([svg], { type: 'image/svg+xml' }))
    allImageUrls.add(url)
    editing.url = url
    editing.name = `${style.text || 'Text'}.svg`
    editing.mimeType = 'image/svg+xml'
    editing.kind = 'text'
    editing.vectorSource = svg
    editing.vectorText = { ...style }
    editing.aspectRatio = 1000 / 320
    pushImageWorkspaceCommand('Edit vector text', before)
  } else {
    const file = new File([svg], `${style.text || 'Text'}.svg`, { type: 'image/svg+xml' })
    await addImageFile(file, { kind: 'text', vectorSource: svg, vectorText: { ...style } })
  }
  vectorDialogOpen.value = false
  vectorEditingOverlayId.value = null
}

function addImageLayerSet(recordHistory = true): number {
  const before = recordHistory ? captureImageWorkspace() : null
  const id = nextImageLayerSetId++
  store.imageLayerSets.push({ id, name: `Image set ${id}`, visible: true })
  store.activeImageLayerSetId = id
  store.activeImageOverlayId = null
  if (before) pushImageWorkspaceCommand('Add layer set', before)
  return id
}

function ensureImageLayerSet(): number {
  const selected = store.imageLayerSets.find((set) => set.id === store.activeImageLayerSetId)
  return selected?.id ?? store.imageLayerSets.at(-1)?.id ?? addImageLayerSet(false)
}

function removeImageOverlayNow(id: number): void {
  const index = store.imageOverlays.findIndex((overlay) => overlay.id === id)
  if (index < 0) return
  store.imageOverlays.splice(index, 1)
  delete store.imageScreenFrames[id]
  if (store.activeImageOverlayId === id) {
    const replacement = [...store.imageOverlays].reverse().find(
      (overlay) => overlay.setId === store.activeImageLayerSetId
    ) ?? store.imageOverlays.at(-1)
    store.activeImageOverlayId = replacement?.id ?? null
    if (replacement) store.activeImageLayerSetId = replacement.setId
  }
}

function removeImageOverlay(id: number): void {
  const before = captureImageWorkspace()
  removeImageOverlayNow(id)
  pushImageWorkspaceCommand('Remove image layer', before)
}

function removeImageLayerSet(id: number): void {
  const before = captureImageWorkspace()
  const overlayIds = store.imageOverlays.filter((overlay) => overlay.setId === id).map((overlay) => overlay.id)
  for (const overlayId of overlayIds) removeImageOverlayNow(overlayId)
  const index = store.imageLayerSets.findIndex((set) => set.id === id)
  if (index >= 0) store.imageLayerSets.splice(index, 1)
  if (store.activeImageLayerSetId === id) {
    store.activeImageLayerSetId = store.imageLayerSets.at(-1)?.id ?? null
    store.activeImageOverlayId = [...store.imageOverlays].reverse().find(
      (overlay) => overlay.setId === store.activeImageLayerSetId
    )?.id ?? null
  }
  pushImageWorkspaceCommand('Remove layer set', before)
}

function toggleImageLayer(id: number): void {
  const before = captureImageWorkspace()
  const overlay = store.imageOverlays.find((layer) => layer.id === id)
  if (!overlay) return
  overlay.visible = !overlay.visible
  pushImageWorkspaceCommand(overlay.visible ? 'Show image layer' : 'Hide image layer', before)
}

function toggleImageLayerLock(id: number): void {
  const before = captureImageWorkspace()
  const overlay = store.imageOverlays.find((layer) => layer.id === id)
  if (!overlay) return
  overlay.locked = !overlay.locked
  pushImageWorkspaceCommand(overlay.locked ? 'Lock image layer' : 'Unlock image layer', before)
}

function toggleImageLayerSet(id: number): void {
  const before = captureImageWorkspace()
  const set = store.imageLayerSets.find((candidate) => candidate.id === id)
  if (!set) return
  set.visible = !set.visible
  pushImageWorkspaceCommand(set.visible ? 'Show layer set' : 'Hide layer set', before)
}

function moveImageLayer(id: number, direction: -1 | 1): void {
  const before = captureImageWorkspace()
  const index = store.imageOverlays.findIndex((overlay) => overlay.id === id)
  if (index < 0) return
  const overlay = store.imageOverlays[index]
  const siblingIndices = store.imageOverlays
    .map((candidate, candidateIndex) => candidate.setId === overlay.setId ? candidateIndex : -1)
    .filter((candidateIndex) => candidateIndex >= 0)
  const siblingPosition = siblingIndices.indexOf(index)
  const targetIndex = siblingIndices[siblingPosition + direction]
  if (targetIndex === undefined) return
  const [moved] = store.imageOverlays.splice(index, 1)
  store.imageOverlays.splice(targetIndex, 0, moved)
  pushImageWorkspaceCommand(direction > 0 ? 'Raise image layer' : 'Lower image layer', before)
}

function togglePaintLayerVisibility(): void {
  const before = store.paintLayerVisible
  const after = !before
  store.paintLayerVisible = after
  pushHistoryCommand({
    label: after ? 'Show paint layer' : 'Hide paint layer',
    undo: () => { store.paintLayerVisible = before },
    redo: () => { store.paintLayerVisible = after },
  })
  syncHistoryFlags()
}

function togglePaintLayerLock(): void {
  const before = store.paintLayerLocked
  const after = !before
  store.paintLayerLocked = after
  pushHistoryCommand({
    label: after ? 'Lock paint layer' : 'Unlock paint layer',
    undo: () => { store.paintLayerLocked = before },
    redo: () => { store.paintLayerLocked = after },
  })
  syncHistoryFlags()
}

function fitView(): void {
  viewer?.fitView()
}

function setViewDirection(direction: ViewDirection): void {
  viewer?.setViewDirection(direction)
}

function orbitFromCompass(azimuth: number, elevation: number): void {
  viewer?.orbitFromCompass(azimuth, elevation)
}

function syncAssemblyState(): void {
  viewer?.setAssemblyState({
    enabled: store.layoutView === 'assembly' && store.mode === 'assemble' && !store.printRealityOpen,
    transformMode: store.assemblyTransformMode,
    snap: store.assemblySnap,
    guides: store.assemblyGuides,
    guideSnap: store.assemblyGuideSnap,
    ghost: store.assemblyGhost,
    lockedInstances: store.assemblyLockedInstances,
    registrationMarks: store.assemblyRegistrationMarks,
    physics: store.assemblyPhysics,
    placeOnFace: store.assemblyPlaceOnFace,
  })
  viewer?.setAssemblySelection(store.assemblySelectedInstance)
}

function setLayoutView(view: LayoutView): void {
  if (!doc) return
  if (store.layoutView === view) {
    if (view === 'assembly' && store.mode !== 'assemble') {
      store.mode = 'assemble'
      store.assemblyPlaceOnFace = false
      store.assemblyPhysics = false
      syncAssemblyState()
    }
    return
  }
  store.layoutView = view
  store.assemblySelectedInstance = null
  store.assemblyPlaceOnFace = false
  if (view !== 'assembly') store.assemblyPhysics = false
  store.mode = view === 'assembly' ? 'assemble' : 'orbit'
  viewer?.setLayoutView(view)
  syncAssemblyState()
}

function onAssemblySelection(instanceIndex: number | null): void {
  store.assemblySelectedInstance = instanceIndex
  if (instanceIndex !== null) store.activeInstance = instanceIndex
}

function onObjectSelection(instanceIndex: number): void {
  selectObject(instanceIndex)
  objectPanelOpen.value = true
}

function onAssemblyTransform(transform: AssemblyTransform): void {
  Object.assign(store.assemblyTransform.positionMm, transform.positionMm)
  Object.assign(store.assemblyTransform.rotationDeg, transform.rotationDeg)
}

function applyAssemblyTransform(): void {
  if (store.assemblyExplode > 0) store.assemblyExplode = 0
  runAssemblyCommand('Edit part transform', () => viewer?.setAssemblyTransform(store.assemblyTransform))
}

function snapAssemblySelection(): void {
  runAssemblyCommand('Snap part', () => { viewer?.snapAssemblySelection() })
}

function alignAssemblySelection(): void {
  runAssemblyCommand('Align part to face lines', () => { viewer?.snapAssemblyToFaceLines() })
}

function resetAssemblySelection(): void {
  runAssemblyCommand('Reset part', () => viewer?.resetAssemblySelection())
}

function resetAssemblyAll(): void {
  runAssemblyCommand('Reset assembly', () => viewer?.resetAssemblyAll())
}

function saveAssemblyPose(): void {
  if (!viewer) return
  const transforms = viewer.getAssemblyTransforms().map((matrix) => matrix.slice())
  const existing = store.assemblyPoses.find((pose) => pose.id === store.activeAssemblyPoseId)
  if (existing) {
    existing.transforms = transforms
    store.assemblyContinuityMessage = `Updated ${existing.name}`
    return
  }
  const pose = { id: nextAssemblyPoseId++, name: `Pose ${store.assemblyPoses.length + 1}`, transforms }
  store.assemblyPoses.push(pose)
  store.activeAssemblyPoseId = pose.id
  store.assemblyContinuityMessage = `Saved ${pose.name}`
}

function loadAssemblyPose(id: number | null): void {
  store.activeAssemblyPoseId = id
  const pose = store.assemblyPoses.find((candidate) => candidate.id === id)
  if (!pose || !viewer) return
  store.assemblyExplode = 0
  viewer.setAssemblyTransforms(pose.transforms)
  store.assemblyContinuityMessage = `Loaded ${pose.name}`
}

function removeAssemblyPose(): void {
  const id = store.activeAssemblyPoseId
  if (id === null) return
  const index = store.assemblyPoses.findIndex((pose) => pose.id === id)
  if (index >= 0) store.assemblyPoses.splice(index, 1)
  store.activeAssemblyPoseId = store.assemblyPoses.at(-1)?.id ?? null
}

function testAssemblyContinuity(): void {
  const result = viewer?.assemblyContinuitySummary()
  if (!result) return
  if (result.touchingPairs === 0) {
    store.assemblyContinuityMessage = `No joined seams · closest gap ${result.closestGapMm.toFixed(1)}mm`
  } else if (store.imageOverlays.some((overlay) => overlay.visible)) {
    store.assemblyContinuityMessage = `${result.touchingPairs} joined seam${result.touchingPairs === 1 ? '' : 's'} · artwork uses shared assembly coordinates`
  } else {
    store.assemblyContinuityMessage = `${result.touchingPairs} joined seam${result.touchingPairs === 1 ? '' : 's'} · add artwork to test continuity`
  }
}

function reframeImages(): void {
  const overlay = store.imageOverlays.find((layer) => layer.id === store.activeImageOverlayId)
  if (!overlay || !viewer) return
  const before = captureImageWorkspace()
  if (store.layoutView !== 'assembly') setLayoutView('assembly')
  overlay.projector = viewer.createImageProjector(overlay.aspectRatio)
  overlay.scale = 1
  overlay.rotationDeg = 0
  overlay.offsetX = 0
  overlay.offsetY = 0
  overlay.mapping = 'planar'
  overlay.surfaceAnchors = undefined
  overlay.showDistortion = false
  pushImageWorkspaceCommand('Reframe image layer', before)
}

function pinActiveImageToSurface(): void {
  const overlay = store.imageOverlays.find((layer) => layer.id === store.activeImageOverlayId)
  if (!overlay || !viewer) return
  const before = captureImageWorkspace()
  const anchors = viewer.projectImageCornersToSurface(overlay)
  if (!anchors) return
  overlay.surfaceAnchors = anchors
  overlay.mapping = 'surface'
  overlay.repeat = false
  pushImageWorkspaceCommand('Wrap image to surface', before)
}

function makeActiveImagePlanar(): void {
  const overlay = store.imageOverlays.find((layer) => layer.id === store.activeImageOverlayId)
  if (!overlay) return
  const before = captureImageWorkspace()
  overlay.mapping = 'planar'
  overlay.showDistortion = false
  pushImageWorkspaceCommand('Use planar image projection', before)
}

function onImageScreenFrames(frames: Record<number, ImageScreenFrame>): void {
  if (!store.imageHandlesVisible) return
  const current = store.imageScreenFrames
  const ids = Object.keys(frames)
  const changed = ids.length !== Object.keys(current).length || ids.some((id) => {
    const next = frames[Number(id)]
    const before = current[Number(id)]
    if (!before) return true
    return next.corners.some((corner, index) => {
      const previous = before.corners[index]
      return Math.abs(corner.x - previous.x) > 0.25 || Math.abs(corner.y - previous.y) > 0.25
    })
  })
  if (changed) store.imageScreenFrames = frames
}

function syncImageLayers(): void {
  if (viewer) {
    for (const overlay of store.imageOverlays) {
      if (!overlay.projector) overlay.projector = viewer.createImageProjector(overlay.aspectRatio)
      if (typeof overlay.mirror !== 'boolean') overlay.mirror = false
    }
  }
  const ordered = orderImageLayers(store.imageOverlays, store.imageLayerSets)
  viewer?.setImageOverlays(ordered, store.imageLayerSets)
}

function toggleAssemblyLock(): void {
  const selected = store.assemblySelectedInstance
  if (selected === null) return
  const before = store.assemblyLockedInstances.slice()
  const after = store.assemblyLockedInstances.includes(selected)
    ? store.assemblyLockedInstances.filter((instance) => instance !== selected)
    : [...store.assemblyLockedInstances, selected]
  store.assemblyLockedInstances = after
  pushHistoryCommand({
    label: after.includes(selected) ? 'Lock part' : 'Unlock part',
    undo: () => { store.assemblyLockedInstances = before.slice() },
    redo: () => { store.assemblyLockedInstances = after.slice() },
  })
  syncHistoryFlags()
}

function finishAssembly(): void {
  store.assemblyPlaceOnFace = false
  store.assemblyPhysics = false
  setLayoutView('print')
}

function onFileChosen(e: Event): void {
  const input = e.target as HTMLInputElement
  const file = input.files?.[0]
  if (file && !store.busy) void openFile(file)
  input.value = ''
}

function resolveFileBatchChoice(choice: { layout: BatchLayoutMode; scope: 'add' | 'replace' }): void {
  if (choice.scope === 'replace') {
    void requestDestructiveAction(() => importFileBatch(choice.layout, choice.scope))
  } else {
    void importFileBatch(choice.layout, choice.scope)
  }
}

function onImageChosen(e: Event): void {
  const input = e.target as HTMLInputElement
  const files = [...(input.files ?? [])]
  void enqueueImageFiles(files)
  input.value = ''
}

async function onDrop(_event: DragEvent): Promise<void> {
  // Geometry belongs to the paired Porca model. Artwork uses Add image.
}

const TOOL_KEYS: Record<string, Tool> = {
  b: 'brush',
  s: 'sphere',
  t: 'triangle',
  x: 'height',
  f: 'fill',
  u: 'region',
  g: 'gap',
  e: 'eraser',
  l: 'lasso',
  i: 'picker',
}

function editableShortcutTarget(target: EventTarget | null): boolean {
  return (
    target instanceof HTMLInputElement ||
    target instanceof HTMLSelectElement ||
    target instanceof HTMLTextAreaElement ||
    (target instanceof HTMLElement && target.isContentEditable)
  )
}

function runShortcut(command: ShortcutCommand): void {
  if (command.kind === 'open') { void openPorcaDraft(); return }
  if (command.kind === 'export') { void applyPorcaPainting(); return }
  if (command.kind.startsWith('assembly')) return
  switch (command.kind) {
    case 'undo':
      undo()
      break
    case 'redo':
      redo()
      break
    case 'fit':
      fitView()
      break
    case 'help':
      shortcutPanelOpen.value = true
      break
    case 'filament':
      if (command.slot <= store.palette.length) store.activeSlot = command.slot
      break
    case 'assembly':
      if (store.layoutView !== 'assembly') setLayoutView('assembly')
      store.mode = 'assemble'
      if (command.mode) {
        store.assemblyPlaceOnFace = false
        store.assemblyPhysics = false
        store.assemblyTransformMode = command.mode
      }
      break
    case 'assembly-deselect':
      store.assemblySelectedInstance = null
      break
    case 'assembly-nudge':
      runAssemblyCommand('Nudge part', () => {
        viewer?.nudgeAssemblySelection(command.x, command.y, command.cameraSpace)
      })
      break
    case 'assembly-physics':
      if (store.layoutView !== 'assembly') setLayoutView('assembly')
      store.mode = 'assemble'
      store.assemblyExplode = 0
      store.assemblyPlaceOnFace = false
      store.assemblyPhysics = !store.assemblyPhysics
      break
    case 'assembly-place-on-face':
      store.assemblyPhysics = false
      store.assemblyPlaceOnFace = !store.assemblyPlaceOnFace
      break
  }
}

function onKeyDown(e: KeyboardEvent): void {
  if (e.key === 'Escape' && paintingControlsOpen.value && !document.querySelector('[aria-modal="true"]')) {
    e.preventDefault()
    void togglePaintingControls()
    return
  }
  if (e.key === 'Escape' && unsavedChangesOpen.value) {
    e.preventDefault()
    void resolveUnsavedChanges('cancel')
    return
  }
  if (e.key === 'Escape' && shortcutPanelOpen.value) {
    e.preventDefault()
    shortcutPanelOpen.value = false
    return
  }
  if (e.key === 'Escape' && pendingMultiSceneFiles.value.length > 0) {
    e.preventDefault()
    cancelFileBatch()
    return
  }
  if (e.key === 'Escape' && pendingSceneFile.value) {
    e.preventDefault()
    void resolveSceneImport('cancel')
    return
  }
  if (e.key === 'Escape' && store.assemblyPlaceOnFace) {
    e.preventDefault()
    store.assemblyPlaceOnFace = false
    return
  }
  if (
    store.busy ||
    shortcutPanelOpen.value ||
    pendingSceneFile.value ||
    pendingMultiSceneFiles.value.length > 0 ||
    unsavedChangesOpen.value
  ) return
  const shortcut = resolveShortcut(e, {
    editing: editableShortcutTarget(e.target),
    hasDocument: Boolean(doc),
    assemblyMode: store.mode === 'assemble',
  })
  if (shortcut) {
    e.preventDefault()
    runShortcut(shortcut)
    return
  }
  if (editableShortcutTarget(e.target) || e.metaKey || e.ctrlKey || e.altKey) return
  const key = e.key.toLowerCase()
  if ((key === 'h' || key === 'o') && store.mode !== 'assemble') {
    store.mode = 'orbit'
    return
  }
  if (key === 'w') {
    store.wireframe = !store.wireframe
    return
  }
  if (e.code === 'BracketLeft' && store.plateLabels.length > 1) {
    selectPlate(store.activePlate - 1)
    return
  }
  if (e.code === 'BracketRight' && store.plateLabels.length > 1) {
    selectPlate(store.activePlate + 1)
    return
  }
  const tool = TOOL_KEYS[key]
  if (tool && store.paintLayerVisible && !store.paintLayerLocked) {
    if (store.mode === 'assemble') {
      store.assemblyPlaceOnFace = false
      store.assemblyPhysics = false
    }
    store.tool = tool
    store.mode = 'paint'
  }
}

watch(
  () => store.palette.map((slot) => slot.color).join(','),
  () => {
    if (paletteRefreshTimer !== null) window.clearTimeout(paletteRefreshTimer)
    // Let picker release render first, then perform one dense mesh recolor.
    paletteRefreshTimer = window.setTimeout(() => {
      paletteRefreshTimer = null
      viewer?.refreshAllColors(displayColorFor)
    }, 90)
  }
)

watch(
  () => [store.printRealityOpen, store.printRealityMode] as const,
  () => viewer?.refreshAllColors(displayColorFor)
)

watch(
  () => store.assemblyExplode,
  (amount) => viewer?.setAssemblyExplosion(amount)
)

watch(
  () => store.assemblyRegistrationMarks,
  () => syncAssemblyState()
)

watch(
  () => store.paintLayerVisible,
  () => {
    viewer?.refreshAllColors(displayColorFor)
    viewer?.invalidatePaintPreview()
  }
)

watch(
  () => store.wireframe,
  (on) => viewer?.setWireframe(on)
)

watch(
  () => store.symmetry,
  (axis) => viewer?.setSymmetry(axis)
)

watch(
  () => [store.sectionView, store.sectionRatio] as const,
  ([enabled, ratio]) => viewer?.setSectionView(enabled, ratio)
)

watch(
  [() => store.imageOverlays, () => store.imageLayerSets],
  syncImageLayers,
  { deep: true, flush: 'sync' }
)

watch(
  () => store.tool,
  (tool) => {
    if (tool !== 'picker' && tool !== 'gap') lastPaintTool = tool
    viewer?.invalidatePaintPreview()
  }
)

watch(
  () => [store.activeInstance, store.mode, store.paintLockedInstances.join(',')] as const,
  ([instance, mode]) => viewer?.setPaintFocus(instance, mode !== 'assemble')
)

watch(
  () => [
    store.mode,
    store.fillMode,
    store.fillAngleDeg,
    store.segmentAngleDeg,
    store.regionAngleDeg,
    store.colorInsideLines,
    store.colorInsideLinesMode,
    store.colorInsideLinesThresholdDeg,
    store.colorInsideLinesDepthMm,
    store.activeSlot,
    store.palette[store.activeSlot - 1]?.color,
    store.symmetry,
    store.activeInstance,
    store.paintLockedInstances.join(','),
    store.heightRangeMm,
    store.heightBandPinned,
    store.heightBandPinned ? store.heightBandStartMm : null,
    store.heightBandPinned ? store.heightBandEndMm : null,
  ] as const,
  () => viewer?.invalidatePaintPreview()
)

watch(
  () => [
    store.layoutView,
    store.mode,
    store.assemblyTransformMode,
    store.assemblySnap,
    store.assemblyGuides,
    store.assemblyGuideSnap,
    store.assemblyGhost,
    store.assemblyLockedInstances.join(','),
    store.assemblySelectedInstance,
    store.assemblyPhysics,
    store.assemblyPlaceOnFace,
    store.printRealityOpen,
  ] as const,
  () => {
    // Exploded layouts are preview-only. Physics must collide with real assembly poses.
    if (store.assemblyPhysics && store.assemblyExplode > 0) store.assemblyExplode = 0
    syncAssemblyState()
  }
)

watch(
  () => [
    store.palette,
    store.imageOverlays,
    store.imageLayerSets,
    store.paintLayerName,
    store.paintLayerVisible,
    store.paintLayerLocked,
    store.paintLockedInstances,
    store.layoutView,
    store.assemblyLockedInstances,
    store.assemblyGuides,
    store.assemblyGuideSnap,
    store.assemblyRegistrationMarks,
    store.assemblyPoses,
    store.activeAssemblyPoseId,
    store.paintDepthMode,
    store.paintDepthWalls,
    store.paintDepthMm,
  ],
  markDocumentDirty,
  { deep: true, flush: 'sync' }
)

function onBeforeUnload(event: BeforeUnloadEvent): void {
  if (!store.documentDirty) return
  event.preventDefault()
  event.returnValue = ''
}

function flushRecovery(): void {
  if (document.visibilityState === 'hidden') void recovery.flush()
}

async function loadPorcaModel(): Promise<void> {
  try {
    const previous = await draftStorage.read().catch(() => null)
    const next = buildGeneratedDocument(porcaBridge.scene.name || 'Model', porcaBridge.meshes,
      porcaBridge.meshes.map((_mesh, objectIndex) => ({objectIndex, matrix: null})))
    next.sourceFilaments = porcaBridge.scene.colors.map((color: string, i: number) => ({color, label: `Filament ${i + 1}`}))
    adoptDocument(next)
    store.mode = 'paint'
    store.layoutView = 'assembly'
    viewer?.setLayoutView('assembly')
    store.assemblyLockedInstances = next.instances.map((_instance, index) => index)
    syncAssemblyState()
    if (previous) await restorePorcaDraft(new File([previous.project], previous.fileName))
  } catch (error) {
    store.error = error instanceof Error ? error.message : 'Your model could not open. Start a new session in Porca.'
  } finally { recoveryChecking.value = false }
}

async function restorePorcaDraft(file: File): Promise<void> {
  const next = await parseModelFile(file)
  if (!porcaBridge.matches(next)) throw new Error('This draft belongs to a different model. Open its painting session in Porca first.')
  const colors = next.paintMeshProject?.palette
  if (!colors || colors.length !== porcaBridge.scene.colors.length || colors.some((slot, i) => slot.color.toLowerCase() !== porcaBridge.scene.colors[i].toLowerCase()))
    throw new Error('This draft uses different filaments. Open its painting session in Porca first.')
  adoptDocument(next)
  store.mode = 'paint'
  store.layoutView = 'assembly'
  viewer?.setLayoutView('assembly')
  store.assemblyLockedInstances = next.instances.map((_instance, index) => index)
  syncAssemblyState()
  session.message = 'Your draft is open. Keep painting, then Apply to Porca.'
}

async function openPorcaDraft(): Promise<void> {
  if (session.state !== 'ready') return
  const input = document.createElement('input')
  input.type = 'file'; input.accept = '.3mf'
  input.addEventListener('change', () => {
    if (input.files?.[0]) void restorePorcaDraft(input.files[0]).catch(error => { store.error = error.message })
  })
  input.click()
}

async function applyPorcaPainting(): Promise<void> {
  if (!doc || !viewer || store.busy || !['ready', 'disconnected'].includes(session.state)) return
  session.state = 'sending'
  store.busy = true
  store.busyMessage = 'Sending your painting to Porca…'
  try {
    if (!porcaSubmission) {
      const edits = await exportEditsByMeshRecord()
      porcaSubmission = porcaBridge.payload((mesh, triangle) => {
        const changes = edits.get(doc!.meshes[mesh])
        const state = changes?.has(triangle) ? changes.get(triangle) ?? null : effectiveState(mesh, triangle)
        return porcaBridge.resolveBase(mesh, state)
      })
    }
    // A lost response must retry the identical transaction, never newer paint.
    let result = await session.connection.submit(porcaSubmission)
    for (let attempt = 0; result.state === 'applying' && attempt < 80; attempt++) {
      await new Promise(resolve => setTimeout(resolve, 250))
      result = await session.connection.status()
    }
    if (result.state === 'applied') {
      session.state = 'applied'
      session.message = 'Applied to Porca. Close the connection window on your computer to review it.'
      store.documentDirty = false
    } else if (result.state === 'rejected') {
      session.state = 'rejected'
      session.message = result.message || 'Porca could not apply this painting. Download your draft before closing this page.'
    } else throw new Error('Porca is still applying your painting.')
  } catch (error) {
    session.state = porcaSubmission ? 'disconnected' : 'ready'
    session.message = porcaSubmission ? `${error instanceof Error ? error.message : 'The connection was interrupted.'} Keep this page open and tap Retry Apply.` :
      error instanceof Error ? error.message : 'Your painting could not be sent. Save your draft and try again.'
  } finally { store.busy = false }
}

onMounted(() => {
  if (!canvasEl.value) return
  viewer = new Viewer(canvasEl.value, {
    paintMaxDepth: (mesh, triangle) => porcaBridge.maxDepth(mesh, triangle),
    settings: () => ({
      tool: store.tool,
      mode: store.mode,
      brushRadiusPx: store.brushRadiusPx,
      sphereRadiusMm: store.sphereRadiusMm,
      activeSlot: store.activeSlot,
      strokeLock: store.strokeLock,
      colorInsideLines: store.colorInsideLines,
      colorInsideLinesMode: store.colorInsideLinesMode,
      colorInsideLinesThresholdDeg: store.colorInsideLinesThresholdDeg,
      colorInsideLinesDepthMm: store.colorInsideLinesDepthMm,
      heightRangeMm: store.heightRangeMm,
      heightBandStartMm: store.heightBandStartMm,
      heightBandEndMm: store.heightBandEndMm,
      heightBandPinned: store.heightBandPinned,
      fillMode: store.fillMode,
      fillAngleDeg: store.fillAngleDeg,
      segmentAngleDeg: store.segmentAngleDeg,
      regionAngleDeg: store.regionAngleDeg,
      pressureSize: store.pressureSize,
      activeInstance: store.activeInstance,
      paintLockedInstances: store.paintLockedInstances,
      activeColor:
        store.tool === 'eraser'
          ? firstFilamentColor()
          : store.palette[store.activeSlot - 1]?.color ?? '#ffffff',
      symmetry: store.symmetry,
    }),
    onStrokeStart,
    onPaintTriangles,
    onPaintStates,
    onStrokeEnd,
    onPickColor,
    paintKey,
    paintState: effectiveState,
    colorForState: displayHexForState,
    onAssemblySelection,
    onObjectSelection,
    onAssemblyTransform,
    onAssemblyEditStart: beginAssemblyEdit,
    onAssemblyEditEnd: (label) => commitAssemblyEdit(label ?? 'Transform part'),
    onAssemblyPlaceOnFaceComplete: () => { store.assemblyPlaceOnFace = false },
    onImageScreenFrames,
    onHeightPreview: (startMm, endMm) => {
      if (store.heightBandPinned) return
      store.heightBandStartMm = startMm
      store.heightBandEndMm = endMm
    },
    onCameraView: (frame) => { cameraView.value = frame },
  })
  syncImageLayers()
  viewer.setSectionView(store.sectionView, store.sectionRatio)
  viewer.setPaintFocus(store.activeInstance, store.mode !== 'assemble')
  syncAssemblyState()
  window.addEventListener('keydown', onKeyDown)
  window.addEventListener('beforeunload', onBeforeUnload)
  document.addEventListener('visibilitychange', flushRecovery)
  void loadPorcaModel()

})

onBeforeUnmount(() => {
  if (paletteRefreshTimer !== null) window.clearTimeout(paletteRefreshTimer)
  paletteRefreshTimer = null
  if (toolCostTimer !== null) window.clearTimeout(toolCostTimer)
  toolCostTimer = null
  window.removeEventListener('keydown', onKeyDown)
  window.removeEventListener('beforeunload', onBeforeUnload)
  document.removeEventListener('visibilitychange', flushRecovery)
  recovery.dispose()
  viewer?.dispose()
  viewer = null
  for (const url of allImageUrls) URL.revokeObjectURL(url)
  allImageUrls.clear()
})
</script>

<template>
  <div class="app" @dragover.prevent @drop="onDrop">
    <Toolbar :controls-open="paintingControlsOpen" @controls="togglePaintingControls"
      @apply="applyPorcaPainting" @save="saveProject" @open="openPorcaDraft" />
    <main class="main" :inert="session.state !== 'ready' || store.busy">
      <ToolRail
        v-if="workspaceRegionOf(store.workspace, 'tool-rail')"
        :class="[
          `workspace-${workspaceRegionOf(store.workspace, 'tool-rail')}`,
          {
            'assembly-paint-rail': store.layoutView === 'assembly',
            'rail-group-active': store.layoutView === 'assembly' && store.mode !== 'assemble',
          },
        ]"
        @undo="undo"
        @redo="redo"
        @fit="fitView"
      />

      <div class="viewport">
        <canvas ref="canvasEl" class="paint-canvas" />
  
        <ViewCompass
          v-if="workspaceRegionOf(store.workspace, 'view-compass')"
          :class="`workspace-${workspaceRegionOf(store.workspace, 'view-compass')}`"
          :frame="cameraView"
          @orient="setViewDirection"
          @orbit="orbitFromCompass"
        />
        <ToolOptions
          :compact="compactControls"
          v-if="store.mode !== 'assemble' && workspaceRegionOf(store.workspace, 'tool-options') && !smartOpen && !store.printRealityOpen"
          :class="[
            `workspace-${workspaceRegionOf(store.workspace, 'tool-options')}`,
            { 'assembly-dual-offset': store.layoutView === 'assembly' },
          ]"
          @gap-fill="gapFill"
        />
        <ImageCanvasHandles
          v-if="store.layoutView === 'assembly'"
          @edit-start="beginImageEdit"
          @edit-end="commitImageEdit('Transform image layer')"
        />
        <PaintScopeIndicator :class="{ 'assembly-layout': store.layoutView === 'assembly' }" />
        <PlateNavigator @select="selectPlate" />
        <div v-if="!store.fileName && !store.busy" class="drop-hint">
          <template v-if="recoveryDraft">
            <div class="drop-hint-title">Pick up where you left off</div>
            <p class="drop-hint-sub recovery-file-name">{{ recoveryDraft.fileName }}</p>
            <div class="drop-hint-actions">
              <button class="btn primary" @click="restoreDraft">Restore work</button>
              <button class="btn" @click="discardDraft">Discard recovery</button>
            </div>
          </template>
          <template v-else>
          <div class="drop-hint-title">
            Paint your model for printing
          </div>
          <div class="drop-hint-sub">
            Open an STL or 3MF, then choose a filament and paint.
          </div>
          <div class="drop-hint-actions">
            <button class="btn primary" :disabled="recoveryChecking" @click="pickFile">Open model</button>
            <button class="btn" :disabled="recoveryChecking" @click="tryExample">Try a practice cup</button>
          </div>
          </template>
          <p v-if="recoveryNotice" class="drop-hint-sub" role="status">{{ recoveryNotice }}</p>
        </div>
      </div>
      <button v-if="compactControls && paintingControlsOpen" class="painting-controls-scrim"
        aria-label="Close painting controls" tabindex="-1" @click="togglePaintingControls" />
      <aside v-show="!compactControls || paintingControlsOpen" id="painting-controls" class="workspace-sidebar" aria-label="Painting controls">
        <button v-if="compactControls" ref="paintingControlsClose" class="btn painting-controls-close" @click="togglePaintingControls">Close painting controls</button>
        <PorcaPalette />
        <ImageOverlayPanel
          @add="pickImage"
          @new-set="addImageLayerSet"
          @remove="removeImageOverlay"
          @remove-set="removeImageLayerSet"
          @reframe="reframeImages"
          @pin-surface="pinActiveImageToSurface"
          @make-planar="makeActiveImagePlanar"
          @add-text="openVectorTextEditor()"
          @edit-text="openVectorTextEditor"
          @begin-edit="beginImageEdit"
          @end-edit="commitImageEdit"
          @toggle-layer="toggleImageLayer"
          @toggle-layer-lock="toggleImageLayerLock"
          @toggle-set="toggleImageLayerSet"
          @move-layer="moveImageLayer"
          @toggle-paint="togglePaintLayerVisibility"
          @toggle-paint-lock="togglePaintLayerLock"
        />
      </aside>

      <SmartPanel
        v-if="smartOpen"
        @preview="smartPreview"
        @apply="smartApply"
        @close="smartClose"
      />
      <ObjectPanel
        v-if="objectPanelOpen"
        @select="selectObject"
        @toggle-lock="toggleObjectPaintLock"
        @assign-color="assignObjectColor"
        @remap-color="remapObjectColor"
        @remap-all="remapAllObjectColors"
        @close="objectPanelOpen = false"
      />
      <PrintRealityPanel
        v-if="store.printRealityOpen"
        :report="printRealityReport"
        @analyze="runPrintReality"
        @make-printable="makeRealityPrintable"
        @close="store.printRealityOpen = false"
      />
    </main>
    <div v-if="store.fileName && recoveryNotice" class="recovery-status" role="status">{{ recoveryNotice }}</div>
    <div v-if="store.error" class="error-banner">
      <span>{{ store.error }}</span>
      <button class="btn small" @click="store.error = null">Dismiss</button>
    </div>
    <div v-if="meshReduceNotice" class="error-banner success-banner">
      <span>{{ meshReduceNotice }}</span>
      <button class="btn small" @click="meshReduceNotice = null">Dismiss</button>
    </div>
    <div v-if="store.busy" class="busy-overlay">{{ store.busyMessage }}</div>
    <ExportDialog
      v-if="exportPanelOpen"
      :report="printRealityReport"
      @close="exportPanelOpen = false"
      @export="confirmExport"
      @analyze="runPrintReality"
      @make-printable="makeRealityPrintable"
      @preview-preflight="openPrintPreflight"
    />
    <VectorDecalDialog
      v-if="vectorDialogOpen"
      :initial="store.imageOverlays.find((overlay) => overlay.id === vectorEditingOverlayId)?.vectorText"
      :base-color="firstFilamentColor()"
      @apply="applyVectorText"
      @close="vectorDialogOpen = false; vectorEditingOverlayId = null"
    />
    <SceneImportDialog
      v-if="pendingSceneFile"
      :current-name="store.fileName || 'Current scene'"
      :dropped-name="pendingSceneFile.name"
      @choose="resolveSceneImport"
    />
    <UnsavedChangesDialog
      v-if="unsavedChangesOpen"
      :file-name="store.fileName || 'current project'"
      @choose="resolveUnsavedChanges"
    />
    <MultiSceneImportDialog
      v-if="pendingMultiSceneFiles.length > 1 && !unsavedChangesOpen"
      :file-count="pendingMultiSceneFiles.length"
      :has-current-scene="Boolean(store.fileName)"
      :current-name="store.fileName || 'current scene'"
      @choose="resolveFileBatchChoice"
      @cancel="cancelFileBatch"
    />
    <ShortcutPanel v-if="shortcutPanelOpen" @close="shortcutPanelOpen = false" />
    <MeshReduceDialog
      v-if="meshReduceOpen"
      :parts="meshReduceParts"
      :initial-mesh-index="meshReduceInitialIndex"
      @apply="reduceMesh"
      @close="meshReduceOpen = false"
    />
    <input ref="fileInput" type="file" accept=".3mf,.stl" hidden @change="onFileChosen" />
    <input ref="imageInput" type="file" accept="image/*" multiple hidden @change="onImageChosen" />
    <TooltipLayer />
  </div>
</template>
