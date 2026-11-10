import { zipSync } from 'fflate'
import type { Document3MF, MeshRecord, PaintState } from '../types.ts'
import type { PrinterExportProfile } from '../printer-profiles.ts'
import { encodeAdaptivePaint, encodeWholeTriangle } from './paint.ts'

const textDecoder = new TextDecoder()
const textEncoder = new TextEncoder()

/**
 * Rewrite a single <triangle .../> tag with a new paint state.
 * null state removes the paint_color attribute entirely.
 */
function rewriteTriangleTag(tag: string, state: PaintState | null): string {
  const stripped = tag.replace(/\s+paint_color="[^"]*"/, '')
  if (state === null) return stripped
  const value =
    state.kind === 'whole'
      ? encodeWholeTriangle(state.slot)
      : state.kind === 'adaptive'
        ? encodeAdaptivePaint(state.tree)
        : state.raw
  const attr = ` paint_color="${value}"`
  const selfClose = stripped.lastIndexOf('/>')
  if (selfClose >= 0) {
    return stripped.slice(0, selfClose).replace(/\s+$/, '') + attr + '/>'
  }
  const close = stripped.lastIndexOf('>')
  return stripped.slice(0, close).replace(/\s+$/, '') + attr + '>'
}

const PROJECT_SETTINGS_PATH = 'Metadata/project_settings.config'

export interface PaintedArchiveOptions {
  /** Files replacing or extending source archive, used by PaintMesh projects. */
  overrides?: ReadonlyMap<string, Uint8Array>
  /** Archive prefixes removed before overrides are added. */
  omitPrefixes?: readonly string[]
  /** Replace source machine identity with selected Orca-compatible preset. Null preserves machine fields. */
  printerProfile?: PrinterExportProfile | null
  /** Orca segmented-region width. Zero means paint through whole model. */
  paintDepthMm?: number
}

/**
 * Slicers only display paint for extruders that exist in the project, so the
 * exported archive must declare at least as many filaments as the palette.
 * Patches (or creates) Metadata/project_settings.config's filament arrays.
 * Orca creates one selectable extruder per array entry; colors alone leave
 * project single-filament until user touches paint tool inside slicer.
 * Returns null when the file already covers every color unchanged.
 */
function patchedProjectSettings(
  archive: Map<string, Uint8Array>,
  filamentColors: string[],
  printerProfile?: PrinterExportProfile | null,
  paintDepthMm?: number
): Uint8Array | null {
  if (filamentColors.length === 0 && paintDepthMm === undefined) return null
  const existing = archive.get(PROJECT_SETTINGS_PATH)
  let config: Record<string, unknown> = {}
  if (existing) {
    try {
      config = JSON.parse(new TextDecoder().decode(existing)) as Record<string, unknown>
    } catch {
      throw new Error('Existing slicer project settings are invalid and cannot be updated safely')
    }
  }
  if (printerProfile) {
    // Never mix source printer G-code/limits with a newly selected machine.
    // Missing values intentionally fall back to Orca's matching system preset.
    config = {}
    config.printer_settings_id = printerProfile.name
    config.printer_model = printerProfile.model
    config.printer_variant = printerProfile.variant
    config.nozzle_diameter = printerProfile.nozzleDiameter
    config.printer_technology = 'FFF'
    if (printerProfile.defaultPrintProfile) {
      config.default_print_profile = printerProfile.defaultPrintProfile
    }
    if (printerProfile.printableArea) config.printable_area = printerProfile.printableArea
    if (printerProfile.printableHeight) config.printable_height = printerProfile.printableHeight
    if (printerProfile.bedExcludeArea) config.bed_exclude_area = printerProfile.bedExcludeArea
    if (printerProfile.printerStructure) config.printer_structure = printerProfile.printerStructure
  }
  if (paintDepthMm !== undefined) {
    config.mmu_segmented_region_max_width = String(Math.max(0, paintDepthMm))
    config.mmu_segmented_region_interlocking_depth = '0'
  }
  const current = Array.isArray(config.filament_colour) ? (config.filament_colour as string[]) : []
  const next = filamentColors.map((c) => c.toUpperCase())
  // Never shrink an existing project's filament list.
  for (let i = next.length; i < current.length; i++) next.push(current[i])
  config.filament_colour = next
  const generic = <T>(value: T): T[] => Array.from({ length: next.length }, () => value)
  config.filament_type = generic('PLA')
  config.filament_settings_id = generic('Generic PLA')
  config.filament_vendor = generic('Generic')
  // Orca's installed Generic PLA profile setting ID.
  config.filament_ids = generic('GFSL99')
  config.filament_diameter = generic('1.75')
  config.filament_density = generic('1.24')
  const beforeLayerChange =
    typeof config.before_layer_change_gcode === 'string'
      ? config.before_layer_change_gcode.trimEnd()
      : ''
  if (!/\bG92\s+E0(?:\D|$)/i.test(beforeLayerChange)) {
    config.before_layer_change_gcode =
      `${beforeLayerChange}${beforeLayerChange ? '\n' : ''}G92 E0\n`
  }
  return textEncoder.encode(JSON.stringify(config, null, 4))
}

/**
 * Build the output archive: every file byte-for-byte identical to the
 * original except model files containing repainted triangles (only the
 * affected <triangle> tags are rewritten) and project_settings.config
 * (filament colors synced to the palette).
 */
export function buildPaintedArchive(
  doc: Document3MF,
  edits: Map<MeshRecord, Map<number, PaintState | null>>,
  filamentColors: string[] = [],
  options: PaintedArchiveOptions = {}
): Uint8Array {
  // Group triangle rewrites by archive file.
  interface Rewrite {
    start: number
    end: number
    tagStart: number
    tagEnd: number
    state: PaintState | null
  }
  const byFile = new Map<string, Rewrite[]>()
  for (const [mesh, triEdits] of edits) {
    if (triEdits.size === 0) continue
    let list = byFile.get(mesh.filePath)
    if (!list) {
      list = []
      byFile.set(mesh.filePath, list)
    }
    for (const [tri, state] of triEdits) {
      const tagStart = mesh.triSpans[tri * 2]
      const tagEnd = mesh.triSpans[tri * 2 + 1]
      list.push({ start: tagStart, end: tagEnd, tagStart, tagEnd, state })
    }
  }

  const outFiles: Record<string, Uint8Array> = {}
  for (const [path, bytes] of doc.archive) {
    if (options.omitPrefixes?.some((prefix) => path.startsWith(prefix))) continue
    const rewrites = byFile.get(path)
    if (!rewrites || rewrites.length === 0) {
      outFiles[path] = bytes
      continue
    }
    rewrites.sort((a, b) => a.start - b.start)
    const text = textDecoder.decode(bytes)
    const parts: string[] = []
    let cursor = 0
    for (const rw of rewrites) {
      parts.push(text.slice(cursor, rw.tagStart))
      parts.push(rewriteTriangleTag(text.slice(rw.tagStart, rw.tagEnd), rw.state))
      cursor = rw.tagEnd
    }
    parts.push(text.slice(cursor))
    outFiles[path] = textEncoder.encode(parts.join(''))
  }

  const settings = patchedProjectSettings(
    doc.archive,
    filamentColors,
    options.printerProfile,
    options.paintDepthMm
  )
  if (settings) outFiles[PROJECT_SETTINGS_PATH] = settings
  for (const [path, bytes] of options.overrides ?? []) outFiles[path] = bytes

  return zipSync(outFiles, { level: 6 })
}

/** Suggested output filename: strip extension, append -painted.3mf */
export function paintedFileName(originalName: string): string {
  const base = originalName.replace(/\.(3mf|stl)$/i, '')
  return `${base}-painted.3mf`
}
