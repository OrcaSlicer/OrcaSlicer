import type { PaintState } from '../types.ts'

export interface HeightPaintTarget<T> {
  instanceIndex: number
  meshIndex: number
  visible: boolean
  value: T
}

export interface HeightPaintUpdate {
  tri: number
  state: PaintState | null
}

export type HeightPaintStateReader = (tri: number) => PaintState | null

/** Paint one world-space height band across every selected, visible instance. */
export function collectHeightPaintUpdates<T>(
  targets: readonly HeightPaintTarget<T>[],
  activeInstance: number | 'all',
  currentState: (meshIndex: number, tri: number) => PaintState | null,
  paintTarget: (value: T, readState: HeightPaintStateReader) => HeightPaintUpdate[]
): Map<number, HeightPaintUpdate[]> {
  const pendingByMesh = new Map<number, Map<number, HeightPaintUpdate>>()
  for (const target of targets) {
    if (!target.visible) continue
    if (activeInstance !== 'all' && target.instanceIndex !== activeInstance) continue

    let pending = pendingByMesh.get(target.meshIndex)
    if (!pending) {
      pending = new Map()
      pendingByMesh.set(target.meshIndex, pending)
    }
    const readState: HeightPaintStateReader = (tri) =>
      pending!.has(tri) ? pending!.get(tri)!.state : currentState(target.meshIndex, tri)
    for (const update of paintTarget(target.value, readState)) pending.set(update.tri, update)
  }

  return new Map(
    [...pendingByMesh].flatMap(([meshIndex, pending]) =>
      pending.size > 0 ? [[meshIndex, [...pending.values()]] as const] : []
    )
  )
}
