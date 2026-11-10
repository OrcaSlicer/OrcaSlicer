import type { Document3MF } from '../types.ts'
import { parse3MFArchive } from './parse.ts'

const textEncoder = new TextEncoder()

const CONTENT_TYPES = `<?xml version="1.0" encoding="UTF-8"?>
<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">
 <Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>
 <Default Extension="model" ContentType="application/vnd.ms-package.3dmanufacturing-3dmodel+xml"/>
</Types>
`

const RELS = `<?xml version="1.0" encoding="UTF-8"?>
<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">
 <Relationship Target="/3D/3dmodel.model" Id="rel-1" Type="http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel"/>
</Relationships>
`

export interface GeneratedObject {
  name: string
  positions: Float32Array
  indices: Uint32Array
  /** paint_color attribute value per triangle (null/undefined = unpainted) */
  paintRaw?: (string | null)[]
  /** Source slicer object id used to retain object-level settings after regeneration. */
  sourceObjectId?: string
}

export interface GeneratedItem {
  objectIndex: number
  /** 3MF row-major 4x3 transform (12 numbers) or null for identity */
  matrix: number[] | null
  plateIndex?: number
  /** Source slicer identity used to retain instance-level settings. */
  sourceObjectId?: string
  sourceInstanceId?: number
}

export interface GeneratedPlate {
  id: string
  name: string
}

/**
 * Minimal plate description. Bambu Studio treats files with BambuStudio
 * metadata as projects and requires at least one plate with a model
 * instance — the CLI segfaults on "plate count 0" without this.
 */
function xmlAttr(value: string): string {
  return value
    .replace(/&/g, '&amp;')
    .replace(/"/g, '&quot;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
}

function getXmlAttr(tag: string, name: string): string | null {
  const match = new RegExp(`(?:^|\\s)${name}="([^"]*)"`).exec(tag)
  return match?.[1] ?? null
}

function replaceXmlAttr(tag: string, name: string, value: string): string {
  const escaped = xmlAttr(value)
  const pattern = new RegExp(`(\\s${name}=")[^"]*(")`)
  if (pattern.test(tag)) return tag.replace(pattern, `$1${escaped}$2`)
  return tag.replace(/\s*\/?>(?=[^>]*$)/, (ending) => ` ${name}="${escaped}"${ending}`)
}

function replaceMetadataValue(block: string, key: string, value: string): string {
  return block.replace(/<metadata\b[^>]*\/?>(?:<\/metadata>)?/g, (tag) => {
    if (getXmlAttr(tag, 'key') !== key) return tag
    return replaceXmlAttr(tag, 'value', value)
  })
}

function normalizedArchivePath(path: string): string {
  return path.replace(/\\/g, '/').replace(/^\//, '')
}

function sourceRootModel(carryFiles?: Map<string, Uint8Array>): string | null {
  if (!carryFiles) return null
  const relationships = carryFiles.get('_rels/.rels')
  if (relationships) {
    const xml = new TextDecoder().decode(relationships)
    for (const match of xml.matchAll(/<Relationship\b[^>]*\/?>(?:<\/Relationship>)?/g)) {
      const type = getXmlAttr(match[0], 'Type') ?? ''
      const target = getXmlAttr(match[0], 'Target')
      if (target && type.toLowerCase().includes('3dmodel')) {
        const bytes = carryFiles.get(normalizedArchivePath(target))
        if (bytes) return new TextDecoder().decode(bytes)
      }
    }
  }
  const fallback = carryFiles.get('3D/3dmodel.model')
  return fallback ? new TextDecoder().decode(fallback) : null
}

function modelEnvelope(source: string | null): { opening: string; metadata: string } {
  if (!source) {
    return {
      opening: '<model unit="millimeter" xml:lang="en-US" xmlns="http://schemas.microsoft.com/3dmanufacturing/core/2015/02" xmlns:BambuStudio="http://schemas.bambulab.com/package/2021">',
      metadata: '<metadata name="Application">BambuStudio-02.08.01.55</metadata>' +
        '<metadata name="BambuStudio:3mfVersion">1</metadata>',
    }
  }
  const opening = source.match(/<model\b[^>]*>/)?.[0]
  if (!opening) return modelEnvelope(null)
  const start = source.indexOf(opening) + opening.length
  const resources = source.indexOf('<resources', start)
  let metadata = resources >= 0 ? source.slice(start, resources) : ''
  if (!/name="BambuStudio:3mfVersion"/.test(metadata)) {
    metadata += '<metadata name="BambuStudio:3mfVersion">1</metadata>'
  }
  return { opening, metadata }
}

function rootRelationships(sourceBytes?: Uint8Array): Uint8Array {
  if (!sourceBytes) return textEncoder.encode(RELS)
  let source = new TextDecoder().decode(sourceBytes)
  let foundModel = false
  source = source.replace(/<Relationship\b[^>]*\/?>(?:<\/Relationship>)?/g, (tag) => {
    const type = getXmlAttr(tag, 'Type') ?? ''
    if (!type.toLowerCase().includes('3dmodel')) return tag
    foundModel = true
    return replaceXmlAttr(tag, 'Target', '/3D/3dmodel.model')
  })
  if (!foundModel) {
    const relationship = '<Relationship Target="/3D/3dmodel.model" Id="paintmesh-model" Type="http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel"/>'
    source = source.includes('</Relationships>')
      ? source.replace('</Relationships>', ` ${relationship}\n</Relationships>`)
      : new TextDecoder().decode(textEncoder.encode(RELS))
  }
  return textEncoder.encode(source)
}

function objectSettingsTemplates(source: string): Map<string, string> {
  const templates = new Map<string, string>()
  const pattern = /<object\b[^>]*>[\s\S]*?<\/object>/g
  for (const match of source.matchAll(pattern)) {
    const id = getXmlAttr(match[0], 'id')
    if (id !== null) templates.set(id, match[0])
  }
  return templates
}

function plateSettingsTemplates(source: string): Map<string, string> {
  const templates = new Map<string, string>()
  const pattern = /<plate\b[^>]*>[\s\S]*?<\/plate>/g
  let fallback = 0
  for (const match of source.matchAll(pattern)) {
    const idMatch = match[0].match(/<metadata\b[^>]*\bkey="plater_id"[^>]*\bvalue="([^"]*)"[^>]*\/?>/)
    templates.set(idMatch?.[1] ?? `#${fallback++}`, match[0])
  }
  return templates
}

function modelInstanceTemplates(source: string): Map<string, string> {
  const templates = new Map<string, string>()
  for (const match of source.matchAll(/<model_instance\b[^>]*>[\s\S]*?<\/model_instance>/g)) {
    let objectId: string | null = null
    let instanceId: string | null = null
    match[0].replace(/<metadata\b[^>]*\/?>(?:<\/metadata>)?/g, (tag) => {
      const key = getXmlAttr(tag, 'key')
      if (key === 'object_id') objectId = getXmlAttr(tag, 'value')
      if (key === 'instance_id') instanceId = getXmlAttr(tag, 'value')
      return tag
    })
    if (objectId !== null && instanceId !== null) templates.set(`${objectId}|${instanceId}`, match[0])
  }
  return templates
}

function generatedObjectSettings(object: GeneratedObject, objectId: number, template?: string): string {
  if (!template) {
    return (
      `  <object id="${objectId}">\n` +
      `    <metadata key="name" value="${xmlAttr(object.name)}"/>\n` +
      '    <metadata key="extruder" value="1"/>\n' +
      '  </object>\n'
    )
  }
  return `${replaceXmlAttr(template, 'id', String(objectId))}\n`
}

function generatedModelInstance(
  objectId: number,
  instanceId: number,
  identifyId: number,
  template?: string
): string {
  if (!template) {
    return (
      '    <model_instance>\n' +
      `      <metadata key="object_id" value="${objectId}"/>\n` +
      `      <metadata key="instance_id" value="${instanceId}"/>\n` +
      `      <metadata key="identify_id" value="${identifyId}"/>\n` +
      '    </model_instance>\n'
    )
  }
  let next = replaceMetadataValue(template, 'object_id', String(objectId))
  next = replaceMetadataValue(next, 'instance_id', String(instanceId))
  next = replaceMetadataValue(next, 'identify_id', String(identifyId))
  return `    ${next.trim()}\n`
}

function modelSettingsConfig(
  objects: GeneratedObject[],
  items: GeneratedItem[],
  plates: GeneratedPlate[],
  sourceBytes?: Uint8Array
): string {
  const source = sourceBytes ? new TextDecoder().decode(sourceBytes) : ''
  const objectTemplates = objectSettingsTemplates(source)
  const plateTemplates = plateSettingsTemplates(source)
  const instanceTemplates = modelInstanceTemplates(source)
  const parts: string[] = ['<?xml version="1.0" encoding="UTF-8"?>\n<config>\n']
  objects.forEach((obj, i) => {
    parts.push(generatedObjectSettings(obj, i + 1, obj.sourceObjectId
      ? objectTemplates.get(obj.sourceObjectId)
      : undefined))
  })

  const objectOccurrences = new Map<number, number>()
  const itemMetadata = items.map((item, identifyIndex) => {
    const instanceId = objectOccurrences.get(item.objectIndex) ?? 0
    objectOccurrences.set(item.objectIndex, instanceId + 1)
    return { item, instanceId, identifyId: identifyIndex + 1 }
  })

  plates.forEach((plate, plateIndex) => {
    const sourcePlate = plateTemplates.get(plate.id) ?? plateTemplates.get(`#${plateIndex}`)
    const platePrefix = sourcePlate
      ? sourcePlate.replace(/<model_instance\b[^>]*>[\s\S]*?<\/model_instance>/g, '').replace(/<\/plate>\s*$/, '')
      : '  <plate>\n' +
        `    <metadata key="plater_id" value="${xmlAttr(plate.id)}"/>\n` +
        `    <metadata key="plater_name" value="${xmlAttr(plate.name)}"/>\n` +
        '    <metadata key="locked" value="false"/>\n'
    parts.push(`${platePrefix.trimEnd()}\n`)
    itemMetadata.forEach(({ item, instanceId, identifyId }) => {
      if ((item.plateIndex ?? 0) !== plateIndex) return
      const sourceKey = item.sourceObjectId === undefined || item.sourceInstanceId === undefined
        ? null
        : `${item.sourceObjectId}|${item.sourceInstanceId}`
      parts.push(generatedModelInstance(
        item.objectIndex + 1,
        instanceId,
        identifyId,
        sourceKey ? instanceTemplates.get(sourceKey) : undefined
      ))
    })
    parts.push('  </plate>\n')
  })
  parts.push('</config>\n')
  return parts.join('')
}

function fmt(n: number): string {
  // Compact float formatting; enough precision for float32 geometry.
  const rounded = n // Session facet identity needs exact Float32 round trips.
  return Object.is(rounded, -0) ? '0' : String(rounded)
}

/**
 * Build a fresh generated 3MF archive around geometry (STL import and mesh
 * subdivision paths), then parse it so the rest of the app sees a normal 3MF
 * document with valid triangle spans for export.
 *
 * `carryFiles` copies selected files (e.g. project_settings.config) from a
 * previous archive so slicer settings survive regeneration.
 */
export function buildGeneratedDocument(
  fileName: string,
  objects: GeneratedObject[],
  items: GeneratedItem[],
  carryFiles?: Map<string, Uint8Array>,
  sourcePlates: GeneratedPlate[] = [{ id: '1', name: 'Plate 1' }]
): Document3MF {
  const plates = sourcePlates.length > 0 ? sourcePlates : [{ id: '1', name: 'Plate 1' }]
  const envelope = modelEnvelope(sourceRootModel(carryFiles))
  const parts: string[] = []
  parts.push('<?xml version="1.0" encoding="UTF-8"?>\n')
  parts.push(envelope.opening)
  parts.push(envelope.metadata)
  parts.push('<resources>')
  objects.forEach((obj, objIndex) => {
    parts.push(`<object id="${objIndex + 1}" type="model"><mesh><vertices>`)
    const { positions, indices, paintRaw } = obj
    for (let i = 0; i < positions.length; i += 3) {
      parts.push(`<vertex x="${fmt(positions[i])}" y="${fmt(positions[i + 1])}" z="${fmt(positions[i + 2])}"/>`)
    }
    parts.push('</vertices><triangles>')
    for (let i = 0, t = 0; i < indices.length; i += 3, t++) {
      const paint = paintRaw?.[t]
      const attr = paint ? ` paint_color="${paint}"` : ''
      parts.push(`<triangle v1="${indices[i]}" v2="${indices[i + 1]}" v3="${indices[i + 2]}"${attr}/>`)
    }
    parts.push('</triangles></mesh></object>')
  })
  parts.push('</resources>')
  parts.push('<build>')
  for (const item of items) {
    const transform = item.matrix ? ` transform="${item.matrix.map(fmt).join(' ')}"` : ''
    parts.push(`<item objectid="${item.objectIndex + 1}"${transform}/>`)
  }
  parts.push('</build>')
  parts.push('</model>\n')

  const archive = new Map<string, Uint8Array>([
    ['[Content_Types].xml', carryFiles?.get('[Content_Types].xml') ?? textEncoder.encode(CONTENT_TYPES)],
    ['_rels/.rels', rootRelationships(carryFiles?.get('_rels/.rels'))],
    ['3D/3dmodel.model', textEncoder.encode(parts.join(''))],
    ['Metadata/model_settings.config', textEncoder.encode(modelSettingsConfig(
      objects,
      items,
      plates,
      carryFiles?.get('Metadata/model_settings.config')
    ))],
  ])
  if (carryFiles) {
    for (const [path, bytes] of carryFiles) {
      if (!archive.has(path)) archive.set(path, bytes)
    }
  }
  return parse3MFArchive(archive, fileName)
}

/**
 * Build a minimal single-object 3MF archive around imported geometry
 * (STL path).
 */
export function documentFromGeometry(
  fileName: string,
  positions: Float32Array,
  indices: Uint32Array
): Document3MF {
  const objectName = fileName.replace(/\.(stl|3mf)$/i, '') || 'Object'
  return buildGeneratedDocument(
    fileName,
    [{ name: objectName, positions, indices }],
    [{ objectIndex: 0, matrix: null }]
  )
}
