export type ViewDirection = readonly [number, number, number]

export interface CameraViewFrame {
  direction: ViewDirection
  up: ViewDirection
}

export interface CompassOrbitDelta { azimuth: number; elevation: number }

export function compassOrbitDelta(dx: number, dy: number, widgetSize: number): CompassOrbitDelta {
  const radiansPerPixel = Math.PI / Math.max(widgetSize, 64)
  return { azimuth: dx * radiansPerPixel, elevation: dy * radiansPerPixel }
}

export function normalizeViewDirection(direction: ViewDirection): [number, number, number] {
  const length = Math.hypot(...direction)
  if (length < 1e-8) return [0.55, -1, 0.65]
  return [direction[0] / length, direction[1] / length, direction[2] / length]
}
