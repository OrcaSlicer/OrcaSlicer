import type { Document3MF } from '../types.ts'
import { buildGeneratedDocument, type GeneratedItem, type GeneratedObject } from './skeleton.ts'

export type CurrentPaintRaw = (meshIndex: number, triangleIndex: number) => string | null
export type BatchLayoutMode = 'assembly' | 'pieces'

interface Bounds2D {
  minX: number
  minY: number
  maxX: number
  maxY: number
}

interface LayoutItem {
  item: GeneratedItem
  bounds: Bounds2D
}

export interface BatchImportResult {
  document: Document3MF
  addedInstanceIndices: number[]
}

const BED_SIZE_MM = 256
const BED_MARGIN_MM = 4
const ITEM_GAP_MM = 4

function sceneFileName(fileName: string): string {
  const stem = fileName.replace(/\.(3mf|stl)$/i, '') || 'scene'
  return `${stem}-scene.3mf`
}

/**
 * Regenerate one 3MF containing both documents. Current paint is supplied by
 * the editor so unsaved strokes become the new scene base. Incoming instances
 * join the chosen current plate while keeping their source transforms.
 */
export function addDocumentToScene(
  current: Document3MF,
  incoming: Document3MF,
  currentPaintRaw: CurrentPaintRaw,
  targetPlateIndex: number
): Document3MF {
  const objects: GeneratedObject[] = []
  const items: GeneratedItem[] = []

  current.meshes.forEach((mesh, meshIndex) => {
    objects.push({
      name: mesh.name,
      positions: mesh.positions,
      indices: mesh.indices,
      paintRaw: mesh.paintRaw.map((_, triangleIndex) => currentPaintRaw(meshIndex, triangleIndex)),
      sourceObjectId: mesh.objectId,
    })
  })

  const incomingObjectOffset = objects.length
  const incomingStem = incoming.fileName.replace(/\.(3mf|stl)$/i, '') || 'Imported'
  incoming.meshes.forEach((mesh) => {
    objects.push({
      name: `${incomingStem} · ${mesh.name}`,
      positions: mesh.positions,
      indices: mesh.indices,
      paintRaw: mesh.paintRaw,
    })
  })

  const currentMeshIndices = new Map(current.meshes.map((mesh, index) => [mesh, index]))
  const currentOccurrences = new Map<string, number>()
  current.instances.forEach((instance) => {
    const objectIndex = currentMeshIndices.get(instance.mesh)
    if (objectIndex === undefined) return
    const sourceObjectId = instance.mesh.objectId
    const sourceInstanceId = currentOccurrences.get(sourceObjectId) ?? 0
    currentOccurrences.set(sourceObjectId, sourceInstanceId + 1)
    items.push({
      objectIndex,
      matrix: instance.matrix,
      plateIndex: instance.plateIndex,
      sourceObjectId,
      sourceInstanceId,
    })
  })

  const incomingMeshIndices = new Map(incoming.meshes.map((mesh, index) => [mesh, index]))
  incoming.instances.forEach((instance) => {
    const meshIndex = incomingMeshIndices.get(instance.mesh)
    if (meshIndex === undefined) return
    items.push({
      objectIndex: incomingObjectOffset + meshIndex,
      matrix: instance.matrix,
      plateIndex: targetPlateIndex,
    })
  })

  const plates = current.plates.map((plate) => ({ id: plate.id, name: plate.name }))
  return buildGeneratedDocument(
    sceneFileName(current.fileName),
    objects,
    items,
    current.archive,
    plates
  )
}

function boundsForInstance(
  positions: Float32Array,
  matrix: number[] | null
): Bounds2D {
  let localMinX = Infinity
  let localMinY = Infinity
  let localMinZ = Infinity
  let localMaxX = -Infinity
  let localMaxY = -Infinity
  let localMaxZ = -Infinity
  for (let i = 0; i < positions.length; i += 3) {
    localMinX = Math.min(localMinX, positions[i])
    localMinY = Math.min(localMinY, positions[i + 1])
    localMinZ = Math.min(localMinZ, positions[i + 2])
    localMaxX = Math.max(localMaxX, positions[i])
    localMaxY = Math.max(localMaxY, positions[i + 1])
    localMaxZ = Math.max(localMaxZ, positions[i + 2])
  }
  const m = matrix ?? [1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0]
  const bounds: Bounds2D = { minX: Infinity, minY: Infinity, maxX: -Infinity, maxY: -Infinity }
  for (const x of [localMinX, localMaxX]) {
    for (const y of [localMinY, localMaxY]) {
      for (const z of [localMinZ, localMaxZ]) {
        const worldX = x * m[0] + y * m[3] + z * m[6] + m[9]
        const worldY = x * m[1] + y * m[4] + z * m[7] + m[10]
        bounds.minX = Math.min(bounds.minX, worldX)
        bounds.minY = Math.min(bounds.minY, worldY)
        bounds.maxX = Math.max(bounds.maxX, worldX)
        bounds.maxY = Math.max(bounds.maxY, worldY)
      }
    }
  }
  return bounds
}

function unionBounds(items: readonly LayoutItem[]): Bounds2D {
  return items.reduce<Bounds2D>(
    (bounds, entry) => ({
      minX: Math.min(bounds.minX, entry.bounds.minX),
      minY: Math.min(bounds.minY, entry.bounds.minY),
      maxX: Math.max(bounds.maxX, entry.bounds.maxX),
      maxY: Math.max(bounds.maxY, entry.bounds.maxY),
    }),
    { minX: Infinity, minY: Infinity, maxX: -Infinity, maxY: -Infinity }
  )
}

function separated(a: Bounds2D, b: Bounds2D, gap = ITEM_GAP_MM): boolean {
  return (
    a.maxX + gap <= b.minX ||
    b.maxX + gap <= a.minX ||
    a.maxY + gap <= b.minY ||
    b.maxY + gap <= a.minY
  )
}

function placeBounds(bounds: Bounds2D, occupied: readonly Bounds2D[]): { dx: number; dy: number; placed: Bounds2D } {
  const width = bounds.maxX - bounds.minX
  const height = bounds.maxY - bounds.minY
  const xs = [...new Set([BED_MARGIN_MM, ...occupied.map((box) => box.maxX + ITEM_GAP_MM)])].sort((a, b) => a - b)
  const ys = [...new Set([BED_MARGIN_MM, ...occupied.map((box) => box.maxY + ITEM_GAP_MM)])].sort((a, b) => a - b)

  for (const y of ys) {
    for (const x of xs) {
      const placed = { minX: x, minY: y, maxX: x + width, maxY: y + height }
      if (placed.maxX > BED_SIZE_MM - BED_MARGIN_MM || placed.maxY > BED_SIZE_MM - BED_MARGIN_MM) continue
      if (occupied.every((other) => separated(placed, other))) {
        return { dx: x - bounds.minX, dy: y - bounds.minY, placed }
      }
    }
  }

  // Oversized/full beds still get a deterministic non-overlapping overflow row.
  const x = occupied.length > 0
    ? Math.max(...occupied.map((box) => box.maxX)) + ITEM_GAP_MM
    : BED_MARGIN_MM
  const y = BED_MARGIN_MM
  return {
    dx: x - bounds.minX,
    dy: y - bounds.minY,
    placed: { minX: x, minY: y, maxX: x + width, maxY: y + height },
  }
}

function translatedMatrix(matrix: number[] | null, dx: number, dy: number): number[] {
  const next = matrix
    ? matrix.slice()
    : [1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0]
  next[9] += dx
  next[10] += dy
  return next
}

/**
 * Atomically add/replace a multi-file drop. Assembly layout treats each file
 * as one packing unit. Pieces layout packs every flattened mesh instance.
 */
export function importDocumentBatch(
  current: Document3MF | null,
  incoming: readonly Document3MF[],
  currentPaintRaw: CurrentPaintRaw | null,
  targetPlateIndex: number,
  layoutMode: BatchLayoutMode
): BatchImportResult {
  if (incoming.length === 0) throw new Error('No models to import')
  const objects: GeneratedObject[] = []
  const items: GeneratedItem[] = []
  const occupied: Bounds2D[] = []

  if (current) {
    current.meshes.forEach((mesh, meshIndex) => {
      objects.push({
        name: mesh.name,
        positions: mesh.positions,
        indices: mesh.indices,
        paintRaw: mesh.paintRaw.map((raw, triangleIndex) =>
          currentPaintRaw ? currentPaintRaw(meshIndex, triangleIndex) : raw
        ),
        sourceObjectId: mesh.objectId,
      })
    })
    const meshIndices = new Map(current.meshes.map((mesh, index) => [mesh, index]))
    const currentOccurrences = new Map<string, number>()
    current.instances.forEach((instance) => {
      const objectIndex = meshIndices.get(instance.mesh)
      if (objectIndex === undefined) return
      const sourceObjectId = instance.mesh.objectId
      const sourceInstanceId = currentOccurrences.get(sourceObjectId) ?? 0
      currentOccurrences.set(sourceObjectId, sourceInstanceId + 1)
      items.push({
        objectIndex,
        matrix: instance.matrix,
        plateIndex: instance.plateIndex,
        sourceObjectId,
        sourceInstanceId,
      })
      if (instance.plateIndex === targetPlateIndex) {
        occupied.push(boundsForInstance(instance.mesh.positions, instance.matrix))
      }
    })
  }

  const currentItemCount = items.length
  const incomingGroups: LayoutItem[][] = []
  for (const [documentIndex, document] of incoming.entries()) {
    const preserveSourceSettings = current === null && documentIndex === 0
    const objectOffset = objects.length
    const stem = document.fileName.replace(/\.(3mf|stl)$/i, '') || 'Imported'
    document.meshes.forEach((mesh) => {
      objects.push({
        name: `${stem} · ${mesh.name}`,
        positions: mesh.positions,
        indices: mesh.indices,
        paintRaw: mesh.paintRaw,
        sourceObjectId: preserveSourceSettings ? mesh.objectId : undefined,
      })
    })
    const meshIndices = new Map(document.meshes.map((mesh, index) => [mesh, index]))
    const sourceOccurrences = new Map<string, number>()
    const documentItems: LayoutItem[] = []
    document.instances.forEach((instance) => {
      const meshIndex = meshIndices.get(instance.mesh)
      if (meshIndex === undefined) return
      const sourceObjectId = instance.mesh.objectId
      const sourceInstanceId = sourceOccurrences.get(sourceObjectId) ?? 0
      sourceOccurrences.set(sourceObjectId, sourceInstanceId + 1)
      documentItems.push({
        item: {
          objectIndex: objectOffset + meshIndex,
          matrix: instance.matrix,
          plateIndex: targetPlateIndex,
          sourceObjectId: preserveSourceSettings ? sourceObjectId : undefined,
          sourceInstanceId: preserveSourceSettings ? sourceInstanceId : undefined,
        },
        bounds: boundsForInstance(instance.mesh.positions, instance.matrix),
      })
    })
    if (layoutMode === 'assembly') incomingGroups.push(documentItems)
    else incomingGroups.push(...documentItems.map((entry) => [entry]))
  }

  for (const group of incomingGroups) {
    if (group.length === 0) continue
    const placement = placeBounds(unionBounds(group), occupied)
    for (const entry of group) {
      entry.item.matrix = translatedMatrix(entry.item.matrix, placement.dx, placement.dy)
      items.push(entry.item)
    }
    occupied.push(placement.placed)
  }

  const source = current ?? incoming[0]
  const plates = current
    ? current.plates.map((plate) => ({ id: plate.id, name: plate.name }))
    : [{ id: '1', name: 'Plate 1' }]
  const suffix = layoutMode === 'assembly' ? 'assembly' : 'pieces'
  const fileName = `${source.fileName.replace(/\.(3mf|stl)$/i, '') || 'scene'}-${suffix}.3mf`
  const document = buildGeneratedDocument(fileName, objects, items, source.archive, plates)
  return {
    document,
    addedInstanceIndices: Array.from(
      { length: items.length - currentItemCount },
      (_, index) => currentItemCount + index
    ),
  }
}
