import type { HistoryCommand } from '../history.ts'
import type {
  FilamentSlot,
  ImageLayerSet,
  ImageOverlay,
  ImageScreenFrame,
} from '../../store.ts'

export interface ImageWorkspaceState {
  imageOverlays: ImageOverlay[]
  imageLayerSets: ImageLayerSet[]
  palette: FilamentSlot[]
  activeSlot: number
  activeImageOverlayId: number | null
  activeImageLayerSetId: number | null
  imageScreenFrames: Record<number, ImageScreenFrame>
}

export interface ImageWorkspaceSnapshot {
  overlays: ImageOverlay[]
  layerSets: ImageLayerSet[]
  palette: FilamentSlot[]
  activeOverlayId: number | null
  activeSetId: number | null
}

function cloneImageOverlay(overlay: ImageOverlay): ImageOverlay {
  return {
    ...overlay,
    surfaceAnchors: overlay.surfaceAnchors?.map((point) => ({ ...point })) as ImageOverlay['surfaceAnchors'],
    projector: {
      ...overlay.projector,
      center: { ...overlay.projector.center },
      right: { ...overlay.projector.right },
      up: { ...overlay.projector.up },
      direction: { ...overlay.projector.direction },
    },
    vectorText: overlay.vectorText ? { ...overlay.vectorText } : undefined,
  }
}

function snapshotUrls(...snapshots: ImageWorkspaceSnapshot[]): Set<string> {
  return new Set(snapshots.flatMap((snapshot) => snapshot.overlays.map((overlay) => overlay.url)))
}

/**
 * Owns image-workspace snapshots and object-URL lifetime across undo branches.
 * Callers only capture, compare, restore, and create commands.
 */
export class ImageWorkspaceHistory {
  private readonly historyUrlReferences = new Map<string, number>()
  private readonly state: ImageWorkspaceState
  private readonly ownedUrls: Set<string>
  private readonly revokeObjectUrl: (url: string) => void

  constructor(
    state: ImageWorkspaceState,
    ownedUrls: Set<string>,
    revokeObjectUrl: (url: string) => void
  ) {
    this.state = state
    this.ownedUrls = ownedUrls
    this.revokeObjectUrl = revokeObjectUrl
  }

  capture(): ImageWorkspaceSnapshot {
    return {
      overlays: this.state.imageOverlays.map(cloneImageOverlay),
      layerSets: this.state.imageLayerSets.map((set) => ({ ...set })),
      palette: this.state.palette.map((slot) => ({ ...slot })),
      activeOverlayId: this.state.activeImageOverlayId,
      activeSetId: this.state.activeImageLayerSetId,
    }
  }

  restore(snapshot: ImageWorkspaceSnapshot): void {
    this.state.imageOverlays.splice(
      0,
      this.state.imageOverlays.length,
      ...snapshot.overlays.map(cloneImageOverlay)
    )
    this.state.imageLayerSets.splice(
      0,
      this.state.imageLayerSets.length,
      ...snapshot.layerSets.map((set) => ({ ...set }))
    )
    this.state.palette.splice(
      0,
      this.state.palette.length,
      ...snapshot.palette.map((slot) => ({ ...slot }))
    )
    this.state.activeSlot = Math.min(this.state.activeSlot, this.state.palette.length)
    this.state.activeImageOverlayId = snapshot.activeOverlayId
    this.state.activeImageLayerSetId = snapshot.activeSetId
    this.state.imageScreenFrames = {}
  }

  snapshotsEqual(a: ImageWorkspaceSnapshot, b: ImageWorkspaceSnapshot): boolean {
    return JSON.stringify(a) === JSON.stringify(b)
  }

  createCommand(label: string, before: ImageWorkspaceSnapshot): HistoryCommand | null {
    const after = this.capture()
    if (this.snapshotsEqual(before, after)) return null
    const retainedUrls = snapshotUrls(before, after)
    this.retainUrls(retainedUrls)
    return {
      label,
      undo: () => this.restore(before),
      redo: () => this.restore(after),
      dispose: () => this.releaseUrls(retainedUrls),
    }
  }

  private retainUrls(urls: ReadonlySet<string>): void {
    for (const url of urls) {
      this.historyUrlReferences.set(url, (this.historyUrlReferences.get(url) ?? 0) + 1)
    }
  }

  private releaseUrls(urls: ReadonlySet<string>): void {
    for (const url of urls) {
      const next = (this.historyUrlReferences.get(url) ?? 1) - 1
      if (next > 0) this.historyUrlReferences.set(url, next)
      else this.historyUrlReferences.delete(url)
    }
    const current = new Set(this.state.imageOverlays.map((overlay) => overlay.url))
    for (const url of this.ownedUrls) {
      if (current.has(url) || this.historyUrlReferences.has(url)) continue
      this.revokeObjectUrl(url)
      this.ownedUrls.delete(url)
    }
  }
}
