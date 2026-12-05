export type ViewOrientation =
  | 'isometric'
  | 'top'
  | 'front'
  | 'left'
  | 'top-front'
  | 'top-left'
  | 'front-left'
  | 'top-front-left'

const ORIENTATION_VECTORS: Record<ViewOrientation, readonly [number, number, number]> = {
  isometric: [0.55, -1, 0.65],
  top: [0, 0, 1],
  front: [0, -1, 0],
  left: [-1, 0, 0],
  'top-front': [0, -1, 1],
  'top-left': [-1, 0, 1],
  'front-left': [-1, -1, 0],
  'top-front-left': [-1, -1, 1],
}

export function viewOrientationVector(
  orientation: ViewOrientation
): readonly [number, number, number] {
  return ORIENTATION_VECTORS[orientation]
}

/** Keep world Z vertical except when looking straight down, where Y points up-screen. */
export function viewOrientationUp(
  orientation: ViewOrientation
): readonly [number, number, number] {
  return orientation === 'top' ? [0, 1, 0] : [0, 0, 1]
}
