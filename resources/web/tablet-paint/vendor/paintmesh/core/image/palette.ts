import type { RasterImage } from './bake.ts'

interface ColorBin {
  key: number
  r: number
  g: number
  b: number
  weight: number
}

interface MutableBin {
  r: number
  g: number
  b: number
  weight: number
}

interface ColorBox {
  bins: ColorBin[]
  weight: number
}

interface Rgb {
  r: number
  g: number
  b: number
}

const MAX_SAMPLED_PIXELS = 65_536
// Filament colors are physical, coarse choices. Treat small RGB variations
// from antialiasing, JPEG noise, and lighting as one usable filament color.
const MERGE_DISTANCE_SQUARED = 48 ** 2

function parseHex(value: string): Rgb | null {
  const match = /^#?([\da-f]{2})([\da-f]{2})([\da-f]{2})$/i.exec(value.trim())
  if (!match) return null
  return {
    r: Number.parseInt(match[1], 16),
    g: Number.parseInt(match[2], 16),
    b: Number.parseInt(match[3], 16),
  }
}

function distanceSquared(a: Rgb, b: Rgb): number {
  return (a.r - b.r) ** 2 + (a.g - b.g) ** 2 + (a.b - b.b) ** 2
}

function toHex(color: Rgb): string {
  const channel = (value: number) => Math.min(255, Math.max(0, Math.round(value)))
    .toString(16)
    .padStart(2, '0')
  return `#${channel(color.r)}${channel(color.g)}${channel(color.b)}`.toUpperCase()
}

function boxWeight(bins: readonly ColorBin[]): number {
  return bins.reduce((sum, bin) => sum + bin.weight, 0)
}

function boxSplitScore(box: ColorBox): { score: number; channel: 'r' | 'g' | 'b' } {
  let channel: 'r' | 'g' | 'b' = 'r'
  let range = -1
  for (const candidate of ['r', 'g', 'b'] as const) {
    const values = box.bins.map((bin) => bin[candidate])
    const candidateRange = Math.max(...values) - Math.min(...values)
    if (candidateRange > range) {
      range = candidateRange
      channel = candidate
    }
  }
  return { score: Math.max(range, 0) * box.weight, channel }
}

function splitBox(box: ColorBox, channel: 'r' | 'g' | 'b'): [ColorBox, ColorBox] | null {
  if (box.bins.length < 2) return null
  const sorted = box.bins.slice().sort((a, b) => a[channel] - b[channel] || a.key - b.key)
  const midpoint = box.weight / 2
  let accumulated = 0
  let splitIndex = 1
  for (let index = 0; index < sorted.length - 1; index++) {
    accumulated += sorted[index].weight
    splitIndex = index + 1
    if (accumulated >= midpoint) break
  }
  const left = sorted.slice(0, splitIndex)
  const right = sorted.slice(splitIndex)
  if (left.length === 0 || right.length === 0) return null
  return [
    { bins: left, weight: boxWeight(left) },
    { bins: right, weight: boxWeight(right) },
  ]
}

function representative(box: ColorBox): Rgb {
  const totals = box.bins.reduce(
    (sum, bin) => ({
      r: sum.r + bin.r * bin.weight,
      g: sum.g + bin.g * bin.weight,
      b: sum.b + bin.b * bin.weight,
    }),
    { r: 0, g: 0, b: 0 }
  )
  const weight = Math.max(box.weight, 1e-9)
  return { r: totals.r / weight, g: totals.g / weight, b: totals.b / weight }
}

/**
 * Extract dominant opaque image colors for slicer filament slots. Median-cut
 * quantization bounds photos/gradients; nearby existing slots are reused.
 */
export function extractImageFilamentColors(
  image: RasterImage,
  existingColors: readonly string[],
  maxColors: number
): string[] {
  const limit = Math.max(0, Math.trunc(maxColors))
  if (limit === 0 || image.width <= 0 || image.height <= 0) return []
  const pixelCount = image.width * image.height
  if (image.data.length < pixelCount * 4) return []
  const stride = Math.max(1, Math.ceil(Math.sqrt(pixelCount / MAX_SAMPLED_PIXELS)))
  const histogram = new Map<number, MutableBin>()
  for (let y = 0; y < image.height; y += stride) {
    for (let x = 0; x < image.width; x += stride) {
      const offset = (y * image.width + x) * 4
      const alpha = image.data[offset + 3] / 255
      if (alpha < 0.1) continue
      const r = image.data[offset]
      const g = image.data[offset + 1]
      const b = image.data[offset + 2]
      const key = (r >> 3) << 10 | (g >> 3) << 5 | (b >> 3)
      const bin = histogram.get(key) ?? { r: 0, g: 0, b: 0, weight: 0 }
      bin.r += r * alpha
      bin.g += g * alpha
      bin.b += b * alpha
      bin.weight += alpha
      histogram.set(key, bin)
    }
  }
  const bins = [...histogram].map(([key, bin]): ColorBin => ({
    key,
    r: bin.r / bin.weight,
    g: bin.g / bin.weight,
    b: bin.b / bin.weight,
    weight: bin.weight,
  }))
  if (bins.length === 0) return []

  const targetBoxes = Math.min(bins.length, Math.max(limit * 4, limit))
  const boxes: ColorBox[] = [{ bins, weight: boxWeight(bins) }]
  while (boxes.length < targetBoxes) {
    let bestIndex = -1
    let bestScore = -1
    let bestChannel: 'r' | 'g' | 'b' = 'r'
    boxes.forEach((box, index) => {
      if (box.bins.length < 2) return
      const { score, channel } = boxSplitScore(box)
      if (score <= bestScore) return
      bestIndex = index
      bestScore = score
      bestChannel = channel
    })
    if (bestIndex < 0) break
    const split = splitBox(boxes[bestIndex], bestChannel)
    if (!split) break
    boxes.splice(bestIndex, 1, ...split)
  }

  const occupied = existingColors.map(parseHex).filter((color): color is Rgb => color !== null)
  const selected: Rgb[] = []
  for (const candidate of boxes
    .map((box) => ({ color: representative(box), weight: box.weight }))
    .sort((a, b) => b.weight - a.weight)) {
    if ([...occupied, ...selected].some(
      (color) => distanceSquared(color, candidate.color) <= MERGE_DISTANCE_SQUARED
    )) continue
    selected.push(candidate.color)
    if (selected.length >= limit) break
  }
  return selected.map(toHex)
}
