import { unzipSync } from 'fflate'
import type { Document3MF, Instance, MeshRecord, Plate } from '../types.ts'
import { readPaintMeshProject } from '../project.ts'
import {
  MAX_MESH_TRIANGLES,
  MAX_MESH_VERTICES,
  MAX_MODEL_INSTANCES,
  MAX_MODEL_OBJECTS,
  createArchiveEntryGuard,
  validateModelFileSize,
} from '../import-limits.ts'

const DEFAULT_MODEL_PATH = '3D/3dmodel.model'
const textDecoder = new TextDecoder()

interface RawComponent {
  objectId: string
  path: string | null
  matrix: number[] | null
}

interface RawObject {
  id: string
  name: string
  mesh: MeshRecord | null
  components: RawComponent[]
}

interface ParsedModelFile {
  objects: Map<string, RawObject>
}

interface RawPlate {
  id: string
  name: string
  /** object id + zero-based instance occurrence within that object */
  members: Set<string>
}

function parseSourceFilaments(archive: Map<string, Uint8Array>): { color: string; label: string }[] {
  const path = [...archive.keys()].find((key) => key.toLowerCase() === 'metadata/project_settings.config')
  if (!path) return []
  try {
    const config = JSON.parse(textDecoder.decode(archive.get(path)!)) as Record<string, unknown>
    const colors = Array.isArray(config.filament_colour) ? config.filament_colour : []
    const labels = Array.isArray(config.filament_settings_id) ? config.filament_settings_id : []
    return colors.slice(0, 32).flatMap((value, index) => {
      if (typeof value !== 'string') return []
      const match = /^#[0-9a-f]{6}/i.exec(value.trim())
      if (!match) return []
      const label = typeof labels[index] === 'string' && labels[index].trim().length > 0
        ? labels[index].trim().slice(0, 200)
        : 'Generic PLA'
      return [{ color: match[0].toLowerCase(), label }]
    })
  } catch {
    return []
  }
}

function getAttr(attrs: string, name: string): string | null {
  // Matches name="..." with optional namespace prefix on the tag's attr string.
  const re = new RegExp(`(?:^|\\s)(?:[\\w.-]+:)?${name}="([^"]*)"`)
  const m = re.exec(attrs)
  return m ? m[1] : null
}

function parseMatrix(value: string | null): number[] | null {
  if (value === null) return null
  const parts = value.trim().split(/\s+/).map(Number)
  if (parts.length !== 12 || parts.some((n) => !Number.isFinite(n))) {
    throw new Error('3MF contains an invalid transform matrix')
  }
  return parts
}

function decodeXml(value: string): string {
  return value.replace(/&(?:#(\d+)|#x([\da-f]+)|amp|lt|gt|quot|apos);/gi, (entity, dec, hex) => {
    if (dec || hex) {
      const codePoint = dec ? Number(dec) : Number.parseInt(hex, 16)
      if (!Number.isInteger(codePoint) || codePoint < 0 || codePoint > 0x10ffff) return '\ufffd'
      if (codePoint >= 0xd800 && codePoint <= 0xdfff) return '\ufffd'
      return String.fromCodePoint(codePoint)
    }
    if (entity === '&amp;') return '&'
    if (entity === '&lt;') return '<'
    if (entity === '&gt;') return '>'
    if (entity === '&quot;') return '"'
    if (entity === '&apos;') return "'"
    return entity
  })
}

function requiredFiniteAttr(attrs: string, name: string, context: string): number {
  const raw = getAttr(attrs, name)
  if (raw === null) throw new Error(`${context} is missing ${name}`)
  const value = Number(raw)
  if (!Number.isFinite(value)) throw new Error(`${context} has invalid ${name}`)
  return value
}

function requiredIndexAttr(attrs: string, name: string, context: string): number {
  const value = requiredFiniteAttr(attrs, name, context)
  if (!Number.isSafeInteger(value) || value < 0) throw new Error(`${context} has invalid ${name}`)
  return value
}

function metadataValues(text: string): Map<string, string> {
  const values = new Map<string, string>()
  const re = /<metadata\b([^>]*?)\/?\s*>/gi
  let m: RegExpExecArray | null
  while ((m = re.exec(text)) !== null) {
    const key = getAttr(m[1], 'key')
    const value = getAttr(m[1], 'value')
    if (key !== null && value !== null) values.set(key, decodeXml(value))
  }
  return values
}

/** Bambu/Orca plate membership lives outside the core model XML. */
function parsePlateMetadata(archive: Map<string, Uint8Array>): RawPlate[] {
  const path = [...archive.keys()].find((key) => key.toLowerCase() === 'metadata/model_settings.config')
  if (!path) return []
  const text = textDecoder.decode(archive.get(path)!)
  const plates: RawPlate[] = []
  const plateRe = /<plate\b[^>]*>([\s\S]*?)<\/plate>/gi
  let m: RegExpExecArray | null
  while ((m = plateRe.exec(text)) !== null) {
    const body = m[1]
    const metadata = metadataValues(body.replace(/<model_instance\b[^>]*>[\s\S]*?<\/model_instance>/gi, ''))
    const id = metadata.get('plater_id') ?? String(plates.length + 1)
    const name = metadata.get('plater_name')?.trim() || `Plate ${plates.length + 1}`
    const members = new Set<string>()
    const instanceRe = /<model_instance\b[^>]*>([\s\S]*?)<\/model_instance>/gi
    let im: RegExpExecArray | null
    while ((im = instanceRe.exec(body)) !== null) {
      const instance = metadataValues(im[1])
      const objectId = instance.get('object_id')
      const instanceId = instance.get('instance_id')
      if (objectId !== undefined && instanceId !== undefined) {
        members.add(`${objectId}|${instanceId}`)
      }
    }
    plates.push({ id, name, members })
  }
  return plates
}

/**
 * Compose two 3MF row-vector 4x3 transforms: result applies `child` first,
 * then `parent` (v' = v * child * parent).
 */
export function composeMatrices(child: number[] | null, parent: number[] | null): number[] | null {
  if (!child) return parent ? parent.slice() : null
  if (!parent) return child.slice()
  const a = child
  const b = parent
  const out = new Array<number>(12)
  for (let i = 0; i < 4; i++) {
    for (let j = 0; j < 3; j++) {
      let v = 0
      for (let k = 0; k < 3; k++) v += a[i * 3 + k] * b[k * 3 + j]
      if (i === 3) v += b[9 + j]
      out[i * 3 + j] = v
    }
  }
  return out
}

function normalizeArchivePath(path: string): string {
  let p = path.replace(/\\/g, '/')
  if (p.startsWith('/')) p = p.slice(1)
  return p
}

/** Locate the root model part via _rels/.rels, with a sensible fallback. */
function findModelPath(archive: Map<string, Uint8Array>): string {
  const rels = archive.get('_rels/.rels')
  if (rels) {
    const text = textDecoder.decode(rels)
    const relRe = /<Relationship\b([^>]*)\/?>/g
    let m: RegExpExecArray | null
    while ((m = relRe.exec(text)) !== null) {
      const type = getAttr(m[1], 'Type') ?? ''
      if (type.toLowerCase().includes('3dmodel')) {
        const target = getAttr(m[1], 'Target')
        if (target) {
          const p = normalizeArchivePath(target)
          if (archive.has(p)) return p
        }
      }
    }
  }
  if (archive.has(DEFAULT_MODEL_PATH)) return DEFAULT_MODEL_PATH
  // Last resort: any .model file.
  for (const key of archive.keys()) {
    if (key.toLowerCase().endsWith('.model')) return key
  }
  throw new Error('No 3D model part found in the 3MF archive')
}

function parseMesh(
  filePath: string,
  objectId: string,
  name: string,
  body: string,
  bodyOffset: number
): MeshRecord | null {
  const vStart = body.indexOf('<vertices')
  const vEnd = body.indexOf('</vertices>')
  const tStart = body.indexOf('<triangles')
  const tEnd = body.indexOf('</triangles>')
  if (vStart < 0 || vEnd < 0 || tStart < 0 || tEnd < 0) return null

  // Vertices
  const vertexText = body.slice(vStart, vEnd)
  const positions: number[] = []
  const vertexRe = /<vertex\b([^>]*?)\/?>/g
  let m: RegExpExecArray | null
  while ((m = vertexRe.exec(vertexText)) !== null) {
    const attrs = m[1]
    if (positions.length / 3 >= MAX_MESH_VERTICES) {
      throw new Error(`Mesh ${name} exceeds ${MAX_MESH_VERTICES.toLocaleString()} vertices`)
    }
    positions.push(
      requiredFiniteAttr(attrs, 'x', `Mesh ${name} vertex`),
      requiredFiniteAttr(attrs, 'y', `Mesh ${name} vertex`),
      requiredFiniteAttr(attrs, 'z', `Mesh ${name} vertex`)
    )
  }
  if (positions.length === 0) throw new Error(`Mesh ${name} contains no vertices`)

  // Triangles, tracking char spans of each tag for later in-place rewriting.
  const triText = body.slice(tStart, tEnd)
  const triOffset = bodyOffset + tStart
  const indices: number[] = []
  const paintRaw: (string | null)[] = []
  const spans: number[] = []
  const triRe = /<triangle\b([^>]*?)\/?>/g
  while ((m = triRe.exec(triText)) !== null) {
    const attrs = m[1]
    if (indices.length / 3 >= MAX_MESH_TRIANGLES) {
      throw new Error(`Mesh ${name} exceeds ${MAX_MESH_TRIANGLES.toLocaleString()} triangles`)
    }
    const v1 = requiredIndexAttr(attrs, 'v1', `Mesh ${name} triangle`)
    const v2 = requiredIndexAttr(attrs, 'v2', `Mesh ${name} triangle`)
    const v3 = requiredIndexAttr(attrs, 'v3', `Mesh ${name} triangle`)
    const vertexCount = positions.length / 3
    if (v1 >= vertexCount || v2 >= vertexCount || v3 >= vertexCount) {
      throw new Error(`Mesh ${name} triangle references a missing vertex`)
    }
    indices.push(v1, v2, v3)
    paintRaw.push(getAttr(attrs, 'paint_color'))
    spans.push(triOffset + m.index, triOffset + m.index + m[0].length)
  }

  if (indices.length === 0) return null
  return {
    filePath,
    objectId,
    name,
    positions: new Float32Array(positions),
    indices: new Uint32Array(indices),
    paintRaw,
    triSpans: new Uint32Array(spans),
  }
}

function parseModelFile(filePath: string, text: string): ParsedModelFile {
  const objects = new Map<string, RawObject>()
  const objectOpenRe = /<object\b([^>]*)>/g
  let m: RegExpExecArray | null
  while ((m = objectOpenRe.exec(text)) !== null) {
    const attrs = m[1]
    if (attrs.endsWith('/')) continue // self-closed object, nothing inside
    const id = getAttr(attrs, 'id')
    if (id === null) continue
    if (objects.has(id)) throw new Error(`3MF model contains duplicate object id ${id}`)
    if (objects.size >= MAX_MODEL_OBJECTS) {
      throw new Error(`3MF exceeds ${MAX_MODEL_OBJECTS.toLocaleString()} objects`)
    }
    const bodyStart = m.index + m[0].length
    const bodyEnd = text.indexOf('</object>', bodyStart)
    if (bodyEnd < 0) continue
    const body = text.slice(bodyStart, bodyEnd)
    const name = getAttr(attrs, 'name') ?? `Object ${id}`

    const components: RawComponent[] = []
    const compRe = /<component\b([^>]*?)\/?>/g
    let cm: RegExpExecArray | null
    while ((cm = compRe.exec(body)) !== null) {
      const cAttrs = cm[1]
      const objectId = getAttr(cAttrs, 'objectid')
      if (objectId === null) continue
      components.push({
        objectId,
        path: getAttr(cAttrs, 'path'),
        matrix: parseMatrix(getAttr(cAttrs, 'transform')),
      })
    }

    const mesh = body.includes('<mesh')
      ? parseMesh(filePath, id, name, body, bodyStart)
      : null
    objects.set(id, { id, name, mesh, components })
    objectOpenRe.lastIndex = bodyEnd
  }
  return { objects }
}

/** Parse a 3MF from an already-unzipped archive map. */
export function parse3MFArchive(archive: Map<string, Uint8Array>, fileName: string): Document3MF {
  const rootPath = findModelPath(archive)
  const fileCache = new Map<string, ParsedModelFile>()

  const getFile = (path: string): ParsedModelFile | null => {
    const norm = normalizeArchivePath(path)
    if (fileCache.has(norm)) return fileCache.get(norm)!
    const bytes = archive.get(norm)
    if (!bytes) return null
    const parsed = parseModelFile(norm, textDecoder.decode(bytes))
    fileCache.set(norm, parsed)
    return parsed
  }

  const rootFile = getFile(rootPath)
  if (!rootFile || rootFile.objects.size === 0) {
    throw new Error('The 3MF model part contains no objects')
  }

  const meshes: MeshRecord[] = []
  const meshKeys = new Map<string, number>() // filePath|objectId -> index in meshes
  const instances: Instance[] = []
  const rawPlates = parsePlateMetadata(archive)
  const plates: Plate[] = (rawPlates.length > 0 ? rawPlates : [{ id: '1', name: 'Plate 1', members: new Set() }])
    .map(({ id, name }) => ({ id, name, instanceIndices: [] }))

  const plateForBuildItem = (objectId: string, instanceId: number): number => {
    if (rawPlates.length === 0) return 0
    const key = `${objectId}|${instanceId}`
    const index = rawPlates.findIndex((plate) => plate.members.has(key))
    // Some producers omit model_instance rows. Keep those objects visible.
    return index >= 0 ? index : 0
  }

  const addInstance = (mesh: MeshRecord, matrix: number[] | null, label: string, plateIndex: number) => {
    if (instances.length >= MAX_MODEL_INSTANCES) {
      throw new Error(`3MF exceeds ${MAX_MODEL_INSTANCES.toLocaleString()} resolved instances`)
    }
    const key = `${mesh.filePath}|${mesh.objectId}`
    if (!meshKeys.has(key)) {
      meshKeys.set(key, meshes.length)
      meshes.push(mesh)
    }
    const instanceIndex = instances.length
    instances.push({ mesh: meshes[meshKeys.get(key)!], matrix, label, plateIndex })
    plates[plateIndex].instanceIndices.push(instanceIndex)
  }

  const resolveObject = (
    filePath: string,
    objectId: string,
    matrix: number[] | null,
    label: string,
    plateIndex: number,
    depth: number,
    stack: Set<string>
  ) => {
    if (depth > 64) throw new Error('3MF component hierarchy is too deep')
    const identity = `${normalizeArchivePath(filePath)}|${objectId}`
    if (stack.has(identity)) throw new Error('3MF component hierarchy contains a cycle')
    const file = getFile(filePath)
    const obj = file?.objects.get(objectId)
    if (!obj) return
    if (obj.mesh) {
      addInstance(obj.mesh, matrix, label || obj.name, plateIndex)
      return
    }
    const nextStack = new Set(stack)
    nextStack.add(identity)
    for (const comp of obj.components) {
      const childPath = comp.path ? normalizeArchivePath(comp.path) : filePath
      const combined = composeMatrices(comp.matrix, matrix)
      resolveObject(childPath, comp.objectId, combined, label || obj.name, plateIndex, depth + 1, nextStack)
    }
  }

  // Build items
  const rootText = textDecoder.decode(archive.get(rootPath)!)
  const buildStart = rootText.indexOf('<build')
  if (buildStart >= 0) {
    const buildEnd = rootText.indexOf('</build>', buildStart)
    const buildText = buildEnd >= 0 ? rootText.slice(buildStart, buildEnd) : rootText.slice(buildStart)
    const itemRe = /<item\b([^>]*?)\/?>/g
    const objectOccurrences = new Map<string, number>()
    let m: RegExpExecArray | null
    while ((m = itemRe.exec(buildText)) !== null) {
      const attrs = m[1]
      const objectId = getAttr(attrs, 'objectid')
      if (objectId === null) continue
      const itemPath = getAttr(attrs, 'path')
      const matrix = parseMatrix(getAttr(attrs, 'transform'))
      const instanceId = objectOccurrences.get(objectId) ?? 0
      objectOccurrences.set(objectId, instanceId + 1)
      const plateIndex = plateForBuildItem(objectId, instanceId)
      resolveObject(itemPath ? normalizeArchivePath(itemPath) : rootPath, objectId, matrix, '', plateIndex, 0, new Set())
    }
  }

  // Fallback: no usable build items — instance every mesh object in the root file.
  if (instances.length === 0) {
    for (const obj of rootFile.objects.values()) {
      if (obj.mesh) addInstance(obj.mesh, null, obj.name, 0)
    }
  }

  if (instances.length === 0) {
    throw new Error('No printable mesh objects found in this 3MF')
  }

  return {
    archive,
    meshes,
    instances,
    plates,
    fileName,
    sourceFilaments: parseSourceFilaments(archive),
    paintMeshProject: readPaintMeshProject(archive),
  }
}

/** Parse a .3mf file buffer. */
export function parse3MF(buffer: ArrayBuffer, fileName: string): Document3MF {
  validateModelFileSize(buffer.byteLength)
  let files: Record<string, Uint8Array>
  try {
    files = unzipSync(new Uint8Array(buffer), {
      filter: createArchiveEntryGuard(),
    })
  } catch (error) {
    if (error instanceof Error && error.message.startsWith('3MF')) throw error
    throw new Error('Not a valid 3MF file (could not read ZIP archive)')
  }
  const archive = new Map<string, Uint8Array>(Object.entries(files))
  return parse3MFArchive(archive, fileName)
}
