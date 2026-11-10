import { mapAdaptiveSlots, stateFromPaintNode } from './adaptive.ts'
import { statesEqual } from './history.ts'
import type { PaintState } from '../types.ts'

export interface ObjectPaintChange {
  tri: number
  before: PaintState | null
  after: PaintState | null
}

export interface ObjectPaintPlan {
  changes: ObjectPaintChange[]
  skippedOpaque: number
}

/** Slot 1 is represented by no paint annotation in clean 3MF output. */
export function wholeObjectPaintState(slot: number): PaintState | null {
  if (!Number.isSafeInteger(slot) || slot < 1) throw new RangeError(`Invalid filament slot ${slot}`)
  return slot === 1 ? null : { kind: 'whole', slot }
}

/** Remap one filament while preserving adaptive child boundaries. */
export function remapObjectPaintState(
  state: PaintState | null,
  from: number,
  to: number
): { state: PaintState | null; skippedOpaque: boolean } {
  if (!Number.isSafeInteger(from) || from < 1 || !Number.isSafeInteger(to) || to < 1) {
    throw new RangeError(`Invalid filament remap ${from} -> ${to}`)
  }
  return remapObjectPaintStateMap(state, new Map([[from, to]]))
}

/** Apply every slot mapping against original state, never cascading destinations. */
export function remapObjectPaintStateMap(
  state: PaintState | null,
  mapping: ReadonlyMap<number, number>
): { state: PaintState | null; skippedOpaque: boolean } {
  const mappedSlot = (slot: number): number => {
    const target = mapping.get(slot) ?? slot
    if (!Number.isSafeInteger(target) || target < 1) throw new RangeError(`Invalid filament target ${target}`)
    return target
  }
  if (state === null) {
    return { state: wholeObjectPaintState(mappedSlot(1)), skippedOpaque: false }
  }
  if (state.kind === 'subdivided') return { state, skippedOpaque: true }
  if (state.kind === 'whole') {
    return {
      state: wholeObjectPaintState(mappedSlot(state.slot)),
      skippedOpaque: false,
    }
  }
  const tree = mapAdaptiveSlots(state.tree, (slot) => {
    const effectiveSlot = slot === 0 ? 1 : slot
    const target = mappedSlot(effectiveSlot)
    return target === 1 ? 0 : target
  })
  return { state: stateFromPaintNode(tree), skippedOpaque: false }
}

export function planWholeObjectColor(
  triangleCount: number,
  stateAt: (triangleIndex: number) => PaintState | null,
  slot: number
): ObjectPaintPlan {
  const after = wholeObjectPaintState(slot)
  const changes: ObjectPaintChange[] = []
  for (let tri = 0; tri < triangleCount; tri++) {
    const before = stateAt(tri)
    if (!statesEqual(before, after)) changes.push({ tri, before, after })
  }
  return { changes, skippedOpaque: 0 }
}

export function planObjectColorRemap(
  triangleCount: number,
  stateAt: (triangleIndex: number) => PaintState | null,
  from: number,
  to: number
): ObjectPaintPlan {
  const changes: ObjectPaintChange[] = []
  let skippedOpaque = 0
  for (let tri = 0; tri < triangleCount; tri++) {
    const before = stateAt(tri)
    const remapped = remapObjectPaintState(before, from, to)
    if (remapped.skippedOpaque) {
      skippedOpaque++
      continue
    }
    if (!statesEqual(before, remapped.state)) changes.push({ tri, before, after: remapped.state })
  }
  return { changes, skippedOpaque }
}

export function planObjectColorMap(
  triangleCount: number,
  stateAt: (triangleIndex: number) => PaintState | null,
  mapping: ReadonlyMap<number, number>
): ObjectPaintPlan {
  const changes: ObjectPaintChange[] = []
  let skippedOpaque = 0
  for (let tri = 0; tri < triangleCount; tri++) {
    const before = stateAt(tri)
    const remapped = remapObjectPaintStateMap(before, mapping)
    if (remapped.skippedOpaque) {
      skippedOpaque++
      continue
    }
    if (!statesEqual(before, remapped.state)) changes.push({ tri, before, after: remapped.state })
  }
  return { changes, skippedOpaque }
}
