export interface HistoryCommand<Scope extends string = string> {
  label: string
  scope?: Scope
  undo(): void
  redo(): void
  dispose?(): void
}

/** Unified command history. One entry equals one completed user action. */
export class CommandHistory<Scope extends string = string> {
  private readonly maxSteps: number
  private undoStack: HistoryCommand<Scope>[] = []
  private redoStack: HistoryCommand<Scope>[] = []

  constructor(maxSteps = 100) {
    this.maxSteps = Math.max(1, Math.trunc(maxSteps))
  }

  push(command: HistoryCommand<Scope>): void {
    this.undoStack.push(command)
    if (this.undoStack.length > this.maxSteps) this.undoStack.shift()?.dispose?.()
    for (const discarded of this.redoStack) discarded.dispose?.()
    this.redoStack.length = 0
  }

  undo(): boolean {
    const command = this.undoStack.pop()
    if (!command) return false
    this.redoStack.push(command)
    try { command.undo() }
    catch (error) { this.redoStack.pop(); this.undoStack.push(command); throw error }
    return true
  }

  redo(): boolean {
    const command = this.redoStack.pop()
    if (!command) return false
    this.undoStack.push(command)
    try { command.redo() }
    catch (error) { this.undoStack.pop(); this.redoStack.push(command); throw error }
    return true
  }

  get canUndo(): boolean { return this.undoStack.length > 0 }
  get canRedo(): boolean { return this.redoStack.length > 0 }
  get undoDepth(): number { return this.undoStack.length }
  get redoDepth(): number { return this.redoStack.length }
  get undoLabel(): string | null { return this.undoStack.at(-1)?.label ?? null }
  get redoLabel(): string | null { return this.redoStack.at(-1)?.label ?? null }
  get undoScope(): Scope | null { return this.undoStack.at(-1)?.scope ?? null }
  get redoScope(): Scope | null { return this.redoStack.at(-1)?.scope ?? null }

  discardUndoAfter(depth: number): void {
    const keep = Math.max(0, Math.min(Math.trunc(depth), this.undoStack.length))
    for (const command of this.undoStack.splice(keep)) command.dispose?.()
    for (const command of this.redoStack) command.dispose?.()
    this.redoStack.length = 0
  }

  clear(): void {
    for (const command of this.undoStack) command.dispose?.()
    for (const command of this.redoStack) command.dispose?.()
    this.undoStack.length = 0
    this.redoStack.length = 0
  }
}
