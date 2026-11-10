export interface InstanceEmphasisContext {
  assemblyEnabled: boolean
  assemblyGhost: boolean
  assemblySelectedInstance: number | null
  paintFocusEnabled: boolean
  paintFocusInstance: number | null
}

export type InstanceEmphasis = 'solid' | 'assembly-ghost' | 'paint-ghost'

/** Focused paint treats context objects as visible guides, never ray blockers. */
export function instanceParticipatesInFocusedPaint(
  instanceIndex: number,
  activeInstance: number | 'all'
): boolean {
  return activeInstance === 'all' || instanceIndex === activeInstance
}

export function instanceEmphasis(
  instanceIndex: number,
  context: InstanceEmphasisContext
): InstanceEmphasis {
  if (
    context.assemblyEnabled &&
    context.assemblyGhost &&
    context.assemblySelectedInstance !== null &&
    instanceIndex !== context.assemblySelectedInstance
  ) return 'assembly-ghost'

  if (
    context.paintFocusEnabled &&
    context.paintFocusInstance !== null &&
    instanceIndex !== context.paintFocusInstance
  ) return 'paint-ghost'

  return 'solid'
}
