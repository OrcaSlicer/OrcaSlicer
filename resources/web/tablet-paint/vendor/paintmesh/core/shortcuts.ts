export type ShortcutCommand =
  | { kind: 'open' }
  | { kind: 'export' }
  | { kind: 'undo' }
  | { kind: 'redo' }
  | { kind: 'fit' }
  | { kind: 'help' }
  | { kind: 'filament'; slot: number }
  | { kind: 'assembly'; mode?: 'translate' | 'rotate' }
  | { kind: 'assembly-deselect' }
  | { kind: 'assembly-nudge'; x: number; y: number; cameraSpace: boolean }
  | { kind: 'assembly-physics' }
  | { kind: 'assembly-place-on-face' }

export interface ShortcutInput {
  key: string
  code?: string
  metaKey?: boolean
  ctrlKey?: boolean
  shiftKey?: boolean
  altKey?: boolean
}

export interface ShortcutContext {
  editing: boolean
  hasDocument: boolean
  assemblyMode: boolean
}

/** Supported Orca-compatible global and assembly shortcuts. */
export function resolveShortcut(
  input: ShortcutInput,
  context: ShortcutContext
): ShortcutCommand | null {
  if (context.editing) return null
  const key = input.key.toLowerCase()
  const command = Boolean(input.metaKey || input.ctrlKey)
  const arrow = key.startsWith('arrow')

  if (key === '?' || (input.code === 'Slash' && input.shiftKey)) return { kind: 'help' }

  if (command) {
    if (key === 'o') return { kind: 'open' }
    if (key === 'z') return { kind: input.shiftKey ? 'redo' : 'undo' }
    if (key === 'y') return { kind: 'redo' }
    if (key === '0' && context.hasDocument) return { kind: 'fit' }
    if ((key === 'e' || key === 'g') && context.hasDocument) return { kind: 'export' }
    if (!arrow) return null
  }

  if (!context.hasDocument || input.altKey || input.metaKey) return null

  if (key === 'm') return { kind: 'assembly', mode: 'translate' }
  if (key === 'r') return { kind: 'assembly', mode: 'rotate' }
  if (key === 'y') return { kind: 'assembly' }
  if (key === 'p') return { kind: 'assembly-physics' }
  if (context.assemblyMode && key === 'f') return { kind: 'assembly-place-on-face' }
  if (!context.assemblyMode && key >= '1' && key <= '9') return { kind: 'filament', slot: Number(key) }

  if (!context.assemblyMode) return null
  if (key === 'escape') return { kind: 'assembly-deselect' }

  const step = input.shiftKey ? 1 : 10
  const cameraSpace = Boolean(input.ctrlKey)
  if (key === 'arrowup') return { kind: 'assembly-nudge', x: 0, y: step, cameraSpace }
  if (key === 'arrowdown') return { kind: 'assembly-nudge', x: 0, y: -step, cameraSpace }
  if (key === 'arrowleft') return { kind: 'assembly-nudge', x: -step, y: 0, cameraSpace }
  if (key === 'arrowright') return { kind: 'assembly-nudge', x: step, y: 0, cameraSpace }
  return null
}
