import type { AdaptivePaintNode, PaintState } from '../types.ts'

export interface PaintDiff {
  meshIndex: number
  tri: number
  before: PaintState | null
  after: PaintState | null
}

const MAX_STEPS = 64

/** Diff-based undo/redo stack. One entry = one stroke / fill operation. */
export class History {
  private undoStack: PaintDiff[][] = []
  private redoStack: PaintDiff[][] = []

  push(diffs: PaintDiff[]): void {
    if (diffs.length === 0) return
    this.undoStack.push(diffs)
    if (this.undoStack.length > MAX_STEPS) this.undoStack.shift()
    this.redoStack.length = 0
  }

  undo(): PaintDiff[] | null {
    const diffs = this.undoStack.pop()
    if (!diffs) return null
    this.redoStack.push(diffs)
    return diffs
  }

  redo(): PaintDiff[] | null {
    const diffs = this.redoStack.pop()
    if (!diffs) return null
    this.undoStack.push(diffs)
    return diffs
  }

  get canUndo(): boolean {
    return this.undoStack.length > 0
  }

  get canRedo(): boolean {
    return this.redoStack.length > 0
  }

  clear(): void {
    this.undoStack.length = 0
    this.redoStack.length = 0
  }
}

export function statesEqual(a: PaintState | null, b: PaintState | null): boolean {
  if (a === b) return true
  if (a === null || b === null) return a === b
  if (a.kind === 'whole' && b.kind === 'whole') return a.slot === b.slot
  if (a.kind === 'adaptive' && b.kind === 'adaptive') return nodesEqual(a.tree, b.tree)
  if (a.kind === 'subdivided' && b.kind === 'subdivided') return a.raw === b.raw
  return false
}

function nodesEqual(a: AdaptivePaintNode, b: AdaptivePaintNode): boolean {
  if (a === b) return true
  if (a.kind !== b.kind) return false
  if (a.kind === 'leaf') return b.kind === 'leaf' && a.slot === b.slot
  if (b.kind !== 'split') return false
  return a.children.every((child, index) => nodesEqual(child, b.children[index]))
}
