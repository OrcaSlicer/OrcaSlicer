export type Tuple3 = readonly [number, number, number]

export interface IndexedGeometry {
  positions: Float32Array
  indices: Uint32Array
}

export interface GeometryBounds {
  min: [number, number, number]
  max: [number, number, number]
  size: [number, number, number]
  center: [number, number, number]
}

export interface PreparedPieceLayout {
  /** 3MF 4x3 matrices placing pieces on printer bed. */
  printMatrices: number[][]
  /** Three.js 4x4 matrices restoring pieces to joined pose. */
  assemblyMatrices: number[][]
  fitsSingleBed: boolean
}

export function geometryBounds(geometry: IndexedGeometry): GeometryBounds {
  if (geometry.positions.length < 3) throw new Error('Model has no vertices')
  const min: [number, number, number] = [Infinity, Infinity, Infinity]
  const max: [number, number, number] = [-Infinity, -Infinity, -Infinity]
  for (let index = 0; index < geometry.positions.length; index += 3) {
    for (let axis = 0; axis < 3; axis++) {
      const value = geometry.positions[index + axis]
      if (!Number.isFinite(value)) throw new Error('Model contains non-finite coordinates')
      min[axis] = Math.min(min[axis], value)
      max[axis] = Math.max(max[axis], value)
    }
  }
  const size: [number, number, number] = [
    max[0] - min[0],
    max[1] - min[1],
    max[2] - min[2],
  ]
  return {
    min,
    max,
    size,
    center: [
      (min[0] + max[0]) / 2,
      (min[1] + max[1]) / 2,
      (min[2] + max[2]) / 2,
    ],
  }
}

/** Shelf-pack printable pieces while preserving separate joined pose. */
export function planPreparedPieceLayout(
  pieces: readonly IndexedGeometry[],
  bedWidth: number,
  bedDepth: number,
  gap = 4,
  inset = 2
): PreparedPieceLayout {
  if (!(bedWidth > 0 && bedDepth > 0)) throw new Error('Build plate dimensions must be positive')
  let cursorX = inset
  let cursorY = inset
  let rowDepth = 0
  let fitsSingleBed = true
  const printMatrices: number[][] = []
  const assemblyMatrices: number[][] = []

  for (const piece of pieces) {
    const bounds = geometryBounds(piece)
    if (cursorX > inset && cursorX + bounds.size[0] > bedWidth - inset) {
      cursorX = inset
      cursorY += rowDepth + gap
      rowDepth = 0
    }
    fitsSingleBed &&= cursorX + bounds.size[0] <= bedWidth - inset &&
      cursorY + bounds.size[1] <= bedDepth - inset
    const tx = cursorX - bounds.min[0]
    const ty = cursorY - bounds.min[1]
    const tz = -bounds.min[2]
    printMatrices.push([1, 0, 0, 0, 1, 0, 0, 0, 1, tx, ty, tz])
    assemblyMatrices.push([
      1, 0, 0, 0,
      0, 1, 0, 0,
      0, 0, 1, 0,
      bounds.center[0], bounds.center[1], bounds.center[2], 1,
    ])
    cursorX += bounds.size[0] + gap
    rowDepth = Math.max(rowDepth, bounds.size[1])
  }

  return { printMatrices, assemblyMatrices, fitsSingleBed }
}
