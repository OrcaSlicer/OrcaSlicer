export type AdaptivePaintNode =
  | { kind: 'leaf'; slot: number }
  | {
      kind: 'split'
      /** Four midpoint children in geometric order; encoded in reverse for Orca compatibility. */
      children: [AdaptivePaintNode, AdaptivePaintNode, AdaptivePaintNode, AdaptivePaintNode]
    }

export type PaintState =
  | { kind: 'whole'; slot: number }
  | { kind: 'adaptive'; tree: AdaptivePaintNode }
  | { kind: 'subdivided'; raw: string }

export interface MeshRecord {
  /** Archive path of the .model file this mesh came from */
  filePath: string
  /** Object id within that file */
  objectId: string
  name: string
  /** Deduplicated source vertex positions, 3 floats per vertex */
  positions: Float32Array
  /** Vertex indices, 3 per triangle, same order as the source XML */
  indices: Uint32Array
  /** Original paint_color attribute value per triangle (null = none) */
  paintRaw: (string | null)[]
  /** Char offsets of each <triangle .../> tag in the decoded model XML */
  triSpans: Uint32Array // 2 per triangle: start, end (exclusive)
}

export interface Instance {
  mesh: MeshRecord
  /** 3MF row-major 4x3 transform (12 numbers) or null for identity */
  matrix: number[] | null
  label: string
  /** Index into Document3MF.plates. */
  plateIndex: number
}

export interface Plate {
  /** Slicer plate id. Kept as text because vendor metadata is not always numeric. */
  id: string
  name: string
  /** Flattened mesh-instance indices belonging to this plate. */
  instanceIndices: number[]
}

export interface Document3MF {
  archive: Map<string, Uint8Array>
  meshes: MeshRecord[]
  instances: Instance[]
  plates: Plate[]
  fileName: string
  /** Filament definitions imported from slicer project settings. */
  sourceFilaments?: { color: string; label: string }[]
  /** PaintMesh-only editable assembly/image state embedded in project files. */
  paintMeshProject: import('./project.ts').PaintMeshProjectData | null
}
