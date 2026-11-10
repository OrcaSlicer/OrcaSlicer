export interface FilamentOptimization {
  mapping: Map<number, number>
  usedBefore: number
  usedAfter: number
  remappedSlots: number
}

interface Rgb { r: number; g: number; b: number }

function parseHex(value: string): Rgb {
  const match = /^#?([\da-f]{2})([\da-f]{2})([\da-f]{2})$/i.exec(value.trim())
  if (!match) return { r: 128, g: 128, b: 128 }
  return {
    r: Number.parseInt(match[1], 16),
    g: Number.parseInt(match[2], 16),
    b: Number.parseInt(match[3], 16),
  }
}

function distanceSquared(a: Rgb, b: Rgb): number {
  // Green carries more perceived luminance; weight it slightly higher.
  return (a.r - b.r) ** 2 * 0.8 + (a.g - b.g) ** 2 * 1.4 + (a.b - b.b) ** 2
}

/** Merge least-cost used slots into nearest retained physical filament colors. */
export function optimizeFilamentMapping(
  colors: readonly string[],
  slotUsage: readonly number[],
  maxFilaments: number
): FilamentOptimization {
  const target = Math.max(1, Math.min(Math.trunc(maxFilaments), colors.length))
  const used = colors
    .map((_color, index) => index + 1)
    .filter((slot) => (slotUsage[slot] ?? 0) > 0)
  const mapping = new Map<number, number>(colors.map((_color, index) => [index + 1, index + 1]))
  if (used.length <= target) {
    return { mapping, usedBefore: used.length, usedAfter: used.length, remappedSlots: 0 }
  }

  const rgb = colors.map(parseHex)
  const retained = new Set(used)
  const represented = new Map(used.map((slot) => [slot, [slot]]))
  const weight = new Map(used.map((slot) => [slot, Math.max(slotUsage[slot] ?? 0, 1e-6)]))

  while (retained.size > target) {
    let bestSource = -1
    let bestTarget = -1
    let bestCost = Infinity
    for (const source of retained) {
      if (source === 1) continue
      for (const destination of retained) {
        if (destination === source) continue
        const cost = distanceSquared(rgb[source - 1], rgb[destination - 1]) * (weight.get(source) ?? 1)
        if (cost < bestCost) {
          bestCost = cost
          bestSource = source
          bestTarget = destination
        }
      }
    }
    // Single-color edge case: slot 1 may be only removable candidate left.
    if (bestSource < 0) {
      bestSource = [...retained].find((slot) => slot !== 1) ?? [...retained][0]
      bestTarget = [...retained].find((slot) => slot !== bestSource) ?? bestSource
    }
    for (const slot of represented.get(bestSource) ?? [bestSource]) mapping.set(slot, bestTarget)
    represented.set(bestTarget, [
      ...(represented.get(bestTarget) ?? [bestTarget]),
      ...(represented.get(bestSource) ?? [bestSource]),
    ])
    weight.set(bestTarget, (weight.get(bestTarget) ?? 0) + (weight.get(bestSource) ?? 0))
    represented.delete(bestSource)
    retained.delete(bestSource)
  }

  const remappedSlots = used.filter((slot) => mapping.get(slot) !== slot).length
  return { mapping, usedBefore: used.length, usedAfter: retained.size, remappedSlots }
}
