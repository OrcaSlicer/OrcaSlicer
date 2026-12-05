export type AssemblyPointerIntent = 'transform' | 'select' | 'camera'

export interface AssemblyPointerIntentOptions {
  button: number
  overTransformControl: boolean
  hitPart: boolean
  orbitModifier: boolean
}

/** Decide which workspace interaction owns a pointer press. */
export function assemblyPointerIntent({
  button,
  overTransformControl,
  hitPart,
  orbitModifier,
}: AssemblyPointerIntentOptions): AssemblyPointerIntent {
  if (overTransformControl) return 'transform'
  if (orbitModifier) return 'camera'
  if (button === 0 && hitPart) return 'select'
  return 'camera'
}
