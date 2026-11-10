import { maxAdaptiveSlot } from './adaptive.ts'
import { statesEqual } from './history.ts'
import { decodePaintColor } from '../threemf/paint.ts'
import type { Document3MF, PaintState } from '../types.ts'

export interface PaintDocumentSummary {
  triangleCount: number
  subdividedCount: number
  maxSlot: number
}

export interface PaintMutation {
  before: PaintState | null
  after: PaintState | null
  changed: boolean
  subdividedDelta: number
}

function isFinePaint(state: PaintState | null): boolean {
  return state?.kind === 'adaptive' || state?.kind === 'subdivided'
}

/** Owns decoded base paint plus sparse user edits for one loaded document. */
export class PaintDocumentEdits {
  readonly summary: PaintDocumentSummary
  private readonly basePaint: (PaintState | null)[][]
  private readonly edits = new Map<number, Map<number, PaintState | null>>()
  private readonly document: Document3MF

  constructor(document: Document3MF) {
    this.document = document
    let triangleCount = 0
    let subdividedCount = 0
    let maxSlot = 0
    this.basePaint = document.meshes.map((mesh) => {
      const states = mesh.paintRaw.map((raw) => raw ? decodePaintColor(raw) : null)
      triangleCount += states.length
      for (const state of states) {
        if (isFinePaint(state)) subdividedCount++
        if (state?.kind === 'whole') maxSlot = Math.max(maxSlot, state.slot)
        else if (state?.kind === 'adaptive') maxSlot = Math.max(maxSlot, maxAdaptiveSlot(state.tree))
      }
      return states
    })
    this.summary = { triangleCount, subdividedCount, maxSlot }
  }

  state(meshIndex: number, triangleIndex: number): PaintState | null {
    const meshEdits = this.edits.get(meshIndex)
    if (meshEdits?.has(triangleIndex)) return meshEdits.get(triangleIndex) ?? null
    return this.originalState(meshIndex, triangleIndex)
  }

  originalState(meshIndex: number, triangleIndex: number): PaintState | null {
    return this.basePaint[meshIndex]?.[triangleIndex] ?? null
  }

  triangleCount(meshIndex: number): number {
    return this.basePaint[meshIndex]?.length ?? 0
  }

  set(meshIndex: number, triangleIndex: number, state: PaintState | null): PaintMutation {
    const original = this.basePaint[meshIndex]
    if (!original || !Number.isInteger(triangleIndex) || triangleIndex < 0 || triangleIndex >= original.length) {
      throw new RangeError(`Paint triangle ${meshIndex}:${triangleIndex} is outside the document`)
    }
    const before = this.state(meshIndex, triangleIndex)
    if (statesEqual(before, state)) {
      return { before, after: state, changed: false, subdividedDelta: 0 }
    }
    let meshEdits = this.edits.get(meshIndex)
    if (!meshEdits) {
      meshEdits = new Map()
      this.edits.set(meshIndex, meshEdits)
    }
    if (statesEqual(state, original[triangleIndex])) meshEdits.delete(triangleIndex)
    else meshEdits.set(triangleIndex, state)
    if (meshEdits.size === 0) this.edits.delete(meshIndex)
    return {
      before,
      after: state,
      changed: true,
      subdividedDelta: Number(isFinePaint(state)) - Number(isFinePaint(before)),
    }
  }

  editsByMeshRecord(paintLayerVisible = true): Map<Document3MF['meshes'][number], Map<number, PaintState | null>> {
    const byRecord = new Map<Document3MF['meshes'][number], Map<number, PaintState | null>>()
    if (!paintLayerVisible) {
      this.document.meshes.forEach((mesh, meshIndex) => {
        const hidden = new Map<number, PaintState | null>()
        for (let triangleIndex = 0; triangleIndex < mesh.paintRaw.length; triangleIndex++) {
          if (this.state(meshIndex, triangleIndex) !== null || mesh.paintRaw[triangleIndex] !== null) {
            hidden.set(triangleIndex, null)
          }
        }
        if (hidden.size > 0) byRecord.set(mesh, hidden)
      })
      return byRecord
    }
    for (const [meshIndex, meshEdits] of this.edits) {
      const mesh = this.document.meshes[meshIndex]
      if (meshEdits.size > 0 && mesh) byRecord.set(mesh, new Map(meshEdits))
    }
    return byRecord
  }
}
