export interface LayerIdentity {
  id: number
  setId: number
  visible: boolean
}

export interface LayerSetIdentity {
  id: number
  visible: boolean
}

/**
 * Composite shader uses one color texture and one projector-depth texture per
 * image layer. WebGL 2 guarantees at least 16 fragment texture units, so eight
 * layers is the portable ceiling. Asking the shader for more makes the entire
 * image pass fail to link on common Apple GPUs.
 */
export const IMAGE_TEXTURES_PER_COMPOSITE_LAYER = 2
export const MIN_WEBGL2_FRAGMENT_TEXTURE_UNITS = 16
export const MAX_COMPOSITED_IMAGE_LAYERS =
  MIN_WEBGL2_FRAGMENT_TEXTURE_UNITS / IMAGE_TEXTURES_PER_COMPOSITE_LAYER

/** Bottom-to-top layer order: set order first, insertion order within each set. */
export function orderImageLayers<T extends LayerIdentity, S extends LayerSetIdentity>(
  layers: readonly T[],
  sets: readonly S[]
): T[] {
  const ordered = sets.flatMap((set) => layers.filter((layer) => layer.setId === set.id))
  const known = new Set(ordered.map((layer) => layer.id))
  ordered.push(...layers.filter((layer) => !known.has(layer.id)))
  return ordered
}

/** Apply set visibility without mutating editor-owned layer state. */
export function applyImageSetVisibility<T extends LayerIdentity, S extends LayerSetIdentity>(
  layers: readonly T[],
  sets: readonly S[]
): T[] {
  const visibility = new Map(sets.map((set) => [set.id, set.visible]))
  return layers.map((layer) => ({
    ...layer,
    visible: layer.visible && (visibility.get(layer.setId) ?? true),
  }))
}
