import type { Document3MF } from './types.ts'
import { buildGeneratedDocument } from './threemf/skeleton.ts'

export interface InstancePaintDocument {
  document: Document3MF
  materialized: boolean
}

/** Give repeated build instances independent mesh identities for painting. */
export function isolateSharedInstanceMeshes(document: Document3MF): InstancePaintDocument {
  const counts = new Map<Document3MF['meshes'][number], number>()
  for (const instance of document.instances) {
    counts.set(instance.mesh, (counts.get(instance.mesh) ?? 0) + 1)
  }
  if (![...counts.values()].some((count) => count > 1)) {
    return { document, materialized: false }
  }

  // 3MF facet paint belongs to mesh resources, not build instances. Rebuild
  // repeated resources as one object per instance so viewer colors, undo,
  // projected images, and exported paint all share the same independent ID.
  const sourceOccurrences = new Map<string, number>()
  const sourceIdentities = document.instances.map((instance) => {
    const sourceObjectId = instance.mesh.objectId
    const sourceInstanceId = sourceOccurrences.get(sourceObjectId) ?? 0
    sourceOccurrences.set(sourceObjectId, sourceInstanceId + 1)
    return { sourceObjectId, sourceInstanceId }
  })
  const objects = document.instances.map((instance, instanceIndex) => ({
    name: instance.label || instance.mesh.name || `Object ${instanceIndex + 1}`,
    positions: instance.mesh.positions,
    indices: instance.mesh.indices,
    paintRaw: instance.mesh.paintRaw.slice(),
    sourceObjectId: sourceIdentities[instanceIndex].sourceObjectId,
  }))
  const items = document.instances.map((instance, instanceIndex) => ({
    objectIndex: instanceIndex,
    matrix: instance.matrix?.slice() ?? null,
    plateIndex: instance.plateIndex,
    ...sourceIdentities[instanceIndex],
  }))
  const plates = document.plates.map((plate) => ({ id: plate.id, name: plate.name }))
  return {
    document: buildGeneratedDocument(
      document.fileName,
      objects,
      items,
      document.archive,
      plates
    ),
    materialized: true,
  }
}
