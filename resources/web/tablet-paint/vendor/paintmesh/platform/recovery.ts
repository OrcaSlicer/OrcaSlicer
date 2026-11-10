export interface PaintMeshDraft {
  version: 1
  fileName: string
  savedAt: number
  project: Blob
}

export interface DraftStorage {
  read(): Promise<PaintMeshDraft | null>
  write(draft: PaintMeshDraft): Promise<void>
  remove(): Promise<void>
}

/** One complete editable archive; replacing it is an atomic transaction. */
export function browserDraftStorage(key = 'current'): DraftStorage {
  async function database(): Promise<IDBDatabase> {
    return new Promise((resolve, reject) => {
      const request = indexedDB.open('strata.paintmesh.recovery', 1)
      request.onupgradeneeded = () => request.result.createObjectStore('drafts')
      request.onsuccess = () => resolve(request.result)
      request.onerror = () => reject(request.error)
      request.onblocked = () => reject(new Error('Recovery storage is busy'))
    })
  }
  async function transact<T>(mode: IDBTransactionMode, operation: (store: IDBObjectStore) => IDBRequest<T>): Promise<T> {
    const db = await database()
    try {
      return await new Promise<T>((resolve, reject) => {
        const transaction = db.transaction('drafts', mode)
        const request = operation(transaction.objectStore('drafts'))
        transaction.oncomplete = () => resolve(request.result)
        transaction.onabort = () => reject(transaction.error ?? request.error)
        transaction.onerror = () => reject(transaction.error ?? request.error)
      })
    } finally { db.close() }
  }
  return {
    async read() {
      const draft = await transact('readonly', store => store.get(key))
      if (!draft) return null
      if (draft.version !== 1 || typeof draft.fileName !== 'string' || !(draft.project instanceof Blob)) {
        throw new Error('This recovery copy cannot be opened')
      }
      return draft as PaintMeshDraft
    },
    async write(draft) { await transact('readwrite', store => store.put(draft, key)) },
    async remove() { await transact('readwrite', store => store.delete(key)) },
  }
}

/** Debounce expensive archives and serialize writes, including edits made during a save. */
export class DraftRecovery {
  private storage: DraftStorage
  private snapshot: () => Promise<PaintMeshDraft | null>
  private status: (state: 'pending' | 'saved' | 'unavailable') => void
  private delay: number
  private revision = 0
  private savedRevision = 0
  private timer: ReturnType<typeof setTimeout> | null = null
  private running: Promise<void> | null = null
  private disposed = false

  constructor(
    storage: DraftStorage,
    snapshot: () => Promise<PaintMeshDraft | null>,
    status: (state: 'pending' | 'saved' | 'unavailable') => void,
    delay = 1000,
  ) {
    this.storage = storage
    this.snapshot = snapshot
    this.status = status
    this.delay = delay
  }

  changed(): void {
    this.revision++
    this.status('pending')
    // Do not postpone indefinitely during continuous drawing.
    if (!this.timer && !this.disposed) this.timer = setTimeout(() => { void this.flush() }, this.delay)
  }

  async flush(): Promise<void> {
    if (this.timer) clearTimeout(this.timer)
    this.timer = null
    if (this.disposed) return
    if (this.running) return this.running
    this.running = this.savePending()
    try { await this.running } finally { this.running = null }
  }

  private async savePending(): Promise<void> {
    const revision = this.revision
    if (revision === this.savedRevision) return
    try {
      const draft = await this.snapshot()
      // A changed document must never overwrite a newer recovery copy.
      if (this.disposed) return
      if (draft && revision === this.revision) {
        await this.storage.write(draft)
        this.savedRevision = revision
        if (revision === this.revision) this.status('saved')
      }
    } catch {
      this.status('unavailable')
      // Retry on the next edit or explicit flush, not in an error loop.
      if (revision === this.revision) return
    }
    if (!this.disposed && this.savedRevision !== this.revision && !this.timer) {
      this.timer = setTimeout(() => { void this.flush() }, this.delay)
    }
  }

  dispose(): void {
    this.disposed = true
    if (this.timer) clearTimeout(this.timer)
    this.timer = null
  }
}
