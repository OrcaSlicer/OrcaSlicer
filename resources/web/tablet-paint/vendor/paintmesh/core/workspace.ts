export const WORKSPACE_REGIONS = [
  'topLeading',
  'topTrailing',
  'canvasTop',
  'canvasLeft',
  'canvasRight',
] as const

export type WorkspaceRegion = (typeof WORKSPACE_REGIONS)[number]

export const WORKSPACE_ITEMS = [
  'document',
  'objects',
  'layers',
  'export',
  'overflow',
  'view-switch',
  'view-compass',
  'tool-rail',
  'tool-options',
  'palette',
] as const

export type WorkspaceItem = (typeof WORKSPACE_ITEMS)[number]

export interface WorkspaceDefinition {
  version: 1
  id: string
  name: string
  hidden: WorkspaceItem[]
  regions: Record<WorkspaceRegion, WorkspaceItem[]>
}

export const DEFAULT_WORKSPACE: WorkspaceDefinition = {
  version: 1,
  id: 'default',
  name: 'Default',
  hidden: [],
  regions: {
    topLeading: ['document'],
    topTrailing: ['objects', 'layers', 'export', 'overflow'],
    canvasTop: ['view-switch'],
    canvasLeft: ['tool-rail', 'tool-options'],
    canvasRight: ['view-compass', 'palette'],
  },
}

const ITEM_SET = new Set<WorkspaceItem>(WORKSPACE_ITEMS)
const ALLOWED_REGIONS: Record<WorkspaceItem, readonly WorkspaceRegion[]> = {
  document: ['topLeading'],
  objects: ['topTrailing'],
  layers: ['topTrailing'],
  export: ['topTrailing'],
  overflow: ['topTrailing'],
  'view-switch': ['canvasTop'],
  'view-compass': ['canvasLeft', 'canvasRight'],
  'tool-rail': ['canvasLeft', 'canvasRight'],
  'tool-options': ['canvasLeft', 'canvasRight'],
  palette: ['canvasLeft', 'canvasRight'],
}

/**
 * Sanitizes future user-edited layouts. Unknown and duplicate items disappear;
 * missing core items return to their default region. UI stays hidden for now.
 */
export function normalizeWorkspace(candidate?: Partial<WorkspaceDefinition>): WorkspaceDefinition {
  const regions: Record<WorkspaceRegion, WorkspaceItem[]> = {
    topLeading: [],
    topTrailing: [],
    canvasTop: [],
    canvasLeft: [],
    canvasRight: [],
  }
  const seen = new Set<WorkspaceItem>()
  for (const region of WORKSPACE_REGIONS) {
    const items = candidate?.regions?.[region] ?? DEFAULT_WORKSPACE.regions[region]
    for (const item of items) {
      if (!ITEM_SET.has(item) || seen.has(item) || !ALLOWED_REGIONS[item].includes(region)) continue
      seen.add(item)
      regions[region].push(item)
    }
  }
  for (const region of WORKSPACE_REGIONS) {
    for (const item of DEFAULT_WORKSPACE.regions[region]) {
      if (seen.has(item)) continue
      seen.add(item)
      regions[region].push(item)
    }
  }
  return {
    version: 1,
    id: candidate?.id?.trim() || DEFAULT_WORKSPACE.id,
    name: candidate?.name?.trim() || DEFAULT_WORKSPACE.name,
    hidden: [...new Set(candidate?.hidden?.filter((item) => ITEM_SET.has(item)) ?? [])],
    regions,
  }
}

export function createDefaultWorkspace(): WorkspaceDefinition {
  return normalizeWorkspace(DEFAULT_WORKSPACE)
}

export function workspaceHas(
  workspace: WorkspaceDefinition,
  region: WorkspaceRegion,
  item: WorkspaceItem
): boolean {
  return !workspace.hidden.includes(item) && workspace.regions[region].includes(item)
}

export function workspaceRegionOf(
  workspace: WorkspaceDefinition,
  item: WorkspaceItem
): WorkspaceRegion | null {
  if (workspace.hidden.includes(item)) return null
  return WORKSPACE_REGIONS.find((region) => workspace.regions[region].includes(item)) ?? null
}
