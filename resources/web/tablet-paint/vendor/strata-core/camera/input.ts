export type PointerCameraMode = 'rotate' | 'pan'
export type CameraInputMode = 'orbit' | 'paint' | 'assemble' | 'design'

export interface PointerCameraInput {
  pointerType: string
  button: number
  altKey?: boolean
  metaKey?: boolean
  ctrlKey?: boolean
  spaceKey?: boolean
}

export interface TouchCameraInput { pointerType: string; mode: CameraInputMode }
export interface ObjectSelectionTap {
  downX: number
  downY: number
  downTime: number
  upX: number
  upY: number
  upTime: number
  canceled?: boolean
}

export function touchCameraMode(input: TouchCameraInput): PointerCameraMode | null {
  return input.pointerType === 'touch' ? 'rotate' : null
}

/** Camera overrides usable without leaving active editing tool. */
export function pointerCameraMode(input: PointerCameraInput): PointerCameraMode | null {
  if (input.pointerType === 'touch') return null
  if (input.button === 0 && input.spaceKey) return 'pan'
  if (input.button === 2) return 'rotate'
  if (input.button === 1) return 'pan'
  if (input.button === 0 && (input.altKey || input.metaKey || input.ctrlKey)) return 'rotate'
  return null
}

export function isObjectSelectionTap(input: ObjectSelectionTap): boolean {
  return !input.canceled &&
    input.upTime - input.downTime <= 300 &&
    Math.hypot(input.upX - input.downX, input.upY - input.downY) <= 7
}
