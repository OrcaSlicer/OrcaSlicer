import type { AdaptivePaintNode, PaintState } from '../types.ts'

export interface ToolChangeCostMeshInput {
  positions: Float32Array
  indices: Uint32Array
  states: readonly (PaintState | null)[]
}

export interface ToolChangeCostEstimate {
  estimatedSwaps: number
  estimatedPurgeGrams: number
  estimatedAddedMinutes: number
  activeFilaments: number
  /** Approximate painted surface share per 1-based filament slot. */
  slotUsage: number[]
}

function collectNodeSlots(
  node: AdaptivePaintNode,
  slots: Set<number>,
  usage: number[],
  weight: number
): void {
  if (node.kind === 'leaf') {
    const slot = node.slot <= 0 ? 1 : node.slot
    slots.add(slot)
    usage[slot] = (usage[slot] ?? 0) + weight
    return
  }
  for (const child of node.children) collectNodeSlots(child, slots, usage, weight / 4)
}

function collectStateSlots(state: PaintState | null, usage: number[]): Set<number> {
  const slots = new Set<number>()
  if (!state || state.kind === 'subdivided') {
    slots.add(1)
    usage[1] = (usage[1] ?? 0) + 1
  } else if (state.kind === 'whole') {
    const slot = Math.max(1, state.slot)
    slots.add(slot)
    usage[slot] = (usage[slot] ?? 0) + 1
  } else {
    collectNodeSlots(state.tree, slots, usage, 1)
  }
  return slots
}

/** Fast geometry estimate suitable for live UI; detailed preflight remains authoritative. */
export function estimateToolChangeCost(
  meshes: readonly ToolChangeCostMeshInput[],
  layerHeightMm = 0.2
): ToolChangeCostEstimate {
  const safeLayerHeight = Math.max(layerHeightMm, 0.05)
  const layers = new Map<number, Set<number>>()
  const used = new Set<number>()
  const slotUsage: number[] = [0]

  for (const mesh of meshes) {
    const triangleCount = Math.min(mesh.states.length, Math.floor(mesh.indices.length / 3))
    for (let triangle = 0; triangle < triangleCount; triangle++) {
      const stateSlots = collectStateSlots(mesh.states[triangle], slotUsage)
      for (const slot of stateSlots) used.add(slot)
      if (![...stateSlots].some((slot) => slot > 1)) continue

      let z = 0
      for (let corner = 0; corner < 3; corner++) {
        z += mesh.positions[mesh.indices[triangle * 3 + corner] * 3 + 2] ?? 0
      }
      const layer = Math.round((z / 3) / safeLayerHeight)
      let colors = layers.get(layer)
      if (!colors) layers.set(layer, colors = new Set([1]))
      for (const slot of stateSlots) colors.add(slot)
    }
  }

  let estimatedSwaps = 0
  for (const colors of layers.values()) estimatedSwaps += Math.max(0, colors.size - 1) * 2
  return {
    estimatedSwaps,
    estimatedPurgeGrams: Number((estimatedSwaps * 0.45).toFixed(1)),
    estimatedAddedMinutes: Number((estimatedSwaps * 0.18).toFixed(1)),
    activeFilaments: used.size,
    slotUsage,
  }
}
