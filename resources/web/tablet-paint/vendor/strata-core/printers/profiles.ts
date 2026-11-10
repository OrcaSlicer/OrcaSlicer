import {
  GENERATED_PRINTER_EXPORT_PROFILES,
  ORCA_PROFILE_SOURCE_VERSION,
} from './profiles.generated.js'

export { ORCA_PROFILE_SOURCE_VERSION }

export interface PrinterExportProfile {
  id: string
  vendor: string
  /** Exact Orca machine preset name. */
  name: string
  model: string
  variant: string
  nozzleDiameter: string[]
  defaultPrintProfile?: string
  printableArea?: string[]
  printableHeight?: string
  bedExcludeArea?: string[]
  /** Fresh top-down trace of physical bed silhouette, centered around its own bounds. */
  plateOutline?: readonly (readonly [number, number])[]
  plateHoles?: readonly (readonly (readonly [number, number])[])[]
  printerStructure?: string
  /** Orca system-profile identity, retained for catalog diagnostics. */
  settingId?: string
}

/** Canonical Strata Core name. Export-specific name remains as compatibility alias. */
export type PrinterProfile = PrinterExportProfile

export interface PrinterPlatePoint {
  x: number
  y: number
}

export interface PrinterBuildPlate {
  label: string
  points: PrinterPlatePoint[]
  excludedAreas: PrinterPlatePoint[][]
  visualOutline: PrinterPlatePoint[]
  visualHoles: PrinterPlatePoint[][]
  printableHeight: number
}

export interface PrinterPlateBounds {
  minX: number
  minY: number
  minZ: number
  maxX: number
  maxY: number
  maxZ: number
}

export interface PrinterPlateFitReport {
  fits: boolean
  outsideXY: boolean
  outsideZ: boolean
  /**
   * The part reaches under the plate. It is one of the ways `outsideZ` can be
   * true, and the only one that is not "too tall": a part told it is too tall
   * when it is actually sunk into the bed sends people to the wrong setting.
   */
  belowPlate: boolean
  intersectsExcludedArea: boolean
}

export interface CustomPrinterProfileInput {
  name: string
  model: string
  width: number
  depth: number
  height: number
}

export interface SearchPrinterProfilesOptions {
  profiles?: readonly PrinterExportProfile[]
  limit?: number
}

const DEFAULT_PRINTABLE_AREA = ['0x0', '256x0', '256x256', '0x256']
const DEFAULT_PRINTABLE_HEIGHT = 256
const textDecoder = new TextDecoder()

export const PRINTER_EXPORT_PROFILES: readonly PrinterExportProfile[] =
  GENERATED_PRINTER_EXPORT_PROFILES.map((profile) => ({
    ...profile,
    nozzleDiameter: [...profile.nozzleDiameter],
    printableArea: [...profile.printableArea],
    bedExcludeArea: [...profile.bedExcludeArea],
  }))

export const PRINTER_PROFILES: readonly PrinterProfile[] = PRINTER_EXPORT_PROFILES

export function printerExportProfile(id: string): PrinterExportProfile | null {
  return PRINTER_EXPORT_PROFILES.find((candidate) => candidate.id === id) ?? null
}

/** Human label for choosing a machine; nozzle configuration stays export metadata. */
export function printerProfileLabel(profile: PrinterExportProfile): string {
  const withoutParenthesizedNozzle = profile.name.replace(
    /\(\s*\d+(?:\.\d+)?\s*(?:mm\s*)?nozzle\s*\)/giu,
    ''
  )
  const withoutInlineNozzle = withoutParenthesizedNozzle.replace(
    /\b\d+(?:\.\d+)?\s*(?:mm\s*)?((?:[\p{L}\p{N}-]+\s+){0,2})nozzle\b/giu,
    (_match, descriptor: string) => descriptor.trim()
  )
  return withoutInlineNozzle
    .replace(/\s+-\s+/g, ' — ')
    .replace(/\(\s+/g, '(')
    .replace(/\s+\)/g, ')')
    .replace(/\s{2,}/g, ' ')
    .trim() || profile.model
}

function normalizedSearchText(value: string): string {
  return value
    .normalize('NFKD')
    .replace(/[\u0300-\u036f]/g, '')
    .toLocaleLowerCase('en-US')
    .replace(/[^\p{L}\p{N}.]+/gu, ' ')
    .trim()
}

/** Search complete printer catalog without coupling core to picker UI. */
export function searchPrinterProfiles(
  query: string,
  options: SearchPrinterProfilesOptions = {}
): PrinterExportProfile[] {
  const profiles = options.profiles ?? PRINTER_EXPORT_PROFILES
  const normalizedQuery = normalizedSearchText(query)
  const terms = normalizedQuery.split(/\s+/).filter(Boolean)
  const scored = profiles.flatMap((profile) => {
    const label = normalizedSearchText(printerProfileLabel(profile))
    const model = normalizedSearchText(profile.model)
    const vendor = normalizedSearchText(profile.vendor)
    const searchable = normalizedSearchText([
      profile.vendor,
      profile.model,
      profile.name,
      profile.id,
      profile.settingId ?? '',
      profile.nozzleDiameter.join(' '),
    ].join(' '))
    if (!terms.every((term) => searchable.includes(term))) return []
    let score = 100
    if (!normalizedQuery) score = 20
    else if (label === normalizedQuery || model === normalizedQuery) score = 0
    else if (label.startsWith(normalizedQuery)) score = 1
    else if (model.startsWith(normalizedQuery)) score = 2
    else if (vendor.startsWith(normalizedQuery)) score = 3
    else score = 10 + terms.reduce((total, term) => total + searchable.indexOf(term), 0)
    return [{ profile, label, vendor, score }]
  })
  scored.sort((a, b) =>
    a.score - b.score ||
    a.vendor.localeCompare(b.vendor) ||
    a.label.localeCompare(b.label)
  )
  const requestedLimit = options.limit ?? scored.length
  const limit = Math.max(0, Math.trunc(Number.isFinite(requestedLimit) ? requestedLimit : scored.length))
  return scored.slice(0, limit).map(({ profile }) => profile)
}

function boundedDimension(value: number, fallback = 256): number {
  return Math.min(Math.max(Number.isFinite(value) ? value : fallback, 20), 2000)
}

export function customPrinterExportProfile(input: CustomPrinterProfileInput): PrinterExportProfile {
  const width = boundedDimension(input.width)
  const depth = boundedDimension(input.depth)
  const height = boundedDimension(input.height)
  const model = input.model.trim() || 'Custom printer'
  return {
    id: 'custom',
    vendor: 'Custom',
    name: input.name.trim() || `${model} 0.4 nozzle`,
    model,
    variant: '0.4',
    nozzleDiameter: ['0.4'],
    printableArea: ['0x0', `${width}x0`, `${width}x${depth}`, `0x${depth}`],
    printableHeight: String(height),
    bedExcludeArea: [],
  }
}

function stringValue(value: unknown): string | undefined {
  return typeof value === 'string' && value.trim() ? value.trim() : undefined
}

function stringArray(value: unknown): string[] | undefined {
  if (Array.isArray(value)) {
    const values = value.filter((entry): entry is string => typeof entry === 'string')
    return values.length > 0 ? values : undefined
  }
  if (typeof value === 'string') {
    const values = value.split(',').map((entry) => entry.trim()).filter(Boolean)
    return values.length > 0 ? values : undefined
  }
  return undefined
}

function sourceCatalogProfile(name: string | undefined, model: string | undefined, variant: string): PrinterExportProfile | null {
  const normalizedName = name?.toLocaleLowerCase('en-US')
  const normalizedModel = model?.toLocaleLowerCase('en-US')
  return PRINTER_EXPORT_PROFILES.find((profile) =>
    normalizedName && (
      profile.name.toLocaleLowerCase('en-US') === normalizedName ||
      profile.settingId?.toLocaleLowerCase('en-US') === normalizedName
    )
  ) ?? PRINTER_EXPORT_PROFILES.find((profile) =>
    normalizedModel &&
    profile.model.toLocaleLowerCase('en-US') === normalizedModel &&
    profile.variant === variant
  ) ?? null
}

/** Minimal source-machine view used when user keeps imported 3MF printer. */
export function sourcePrinterExportProfile(
  archive: ReadonlyMap<string, Uint8Array>
): PrinterExportProfile | null {
  const path = [...archive.keys()].find(
    (candidate) => candidate.toLocaleLowerCase() === 'metadata/project_settings.config'
  )
  if (!path) return null
  try {
    const config = JSON.parse(textDecoder.decode(archive.get(path)!)) as Record<string, unknown>
    const name = stringValue(config.printer_settings_id)
    const model = stringValue(config.printer_model)
    const printableArea = stringArray(config.printable_area)
    if (!name && !model && !printableArea) return null
    const variant = stringValue(config.printer_variant) ?? '0.4'
    const catalogProfile = sourceCatalogProfile(name, model, variant)
    return {
      id: 'keep-source',
      vendor: catalogProfile?.vendor ?? 'Imported',
      name: name ?? catalogProfile?.name ?? model ?? 'Imported printer',
      model: model ?? catalogProfile?.model ?? name ?? 'Imported printer',
      variant,
      nozzleDiameter: stringArray(config.nozzle_diameter) ?? catalogProfile?.nozzleDiameter ?? ['0.4'],
      defaultPrintProfile: stringValue(config.default_print_profile) ?? catalogProfile?.defaultPrintProfile,
      printableArea: printableArea ?? catalogProfile?.printableArea,
      printableHeight: stringValue(config.printable_height) ?? catalogProfile?.printableHeight,
      bedExcludeArea: stringArray(config.bed_exclude_area) ?? catalogProfile?.bedExcludeArea,
      plateOutline: catalogProfile?.plateOutline,
      plateHoles: catalogProfile?.plateHoles,
      printerStructure: stringValue(config.printer_structure) ?? catalogProfile?.printerStructure,
      settingId: catalogProfile?.settingId,
    }
  } catch {
    return null
  }
}

export function parsePrinterPlatePoint(value: string): PrinterPlatePoint | null {
  const match = /^\s*([+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?)x([+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?)\s*$/.exec(value)
  if (!match) return null
  const x = Number(match[1])
  const y = Number(match[2])
  return Number.isFinite(x) && Number.isFinite(y) ? { x, y } : null
}

function polygon(values: readonly string[] | undefined): PrinterPlatePoint[] | null {
  if (!values || values.length < 3 || values.length > 2048) return null
  const points = values.map(parsePrinterPlatePoint)
  return points.every((point): point is PrinterPlatePoint => point !== null) ? points : null
}

function coordinatePolygon(values: readonly (readonly [number, number])[] | undefined): PrinterPlatePoint[] | null {
  if (!values || values.length < 3 || values.length > 2048) return null
  const points = values.map(([x, y]) => ({ x: Number(x), y: Number(y) }))
  return points.every((point) => Number.isFinite(point.x) && Number.isFinite(point.y)) ? points : null
}

export function printerBuildPlate(profile: PrinterExportProfile | null): PrinterBuildPlate {
  const points = polygon(profile?.printableArea) ?? polygon(DEFAULT_PRINTABLE_AREA)!
  const excluded = polygon(profile?.bedExcludeArea)
  const centerX = (Math.min(...points.map((point) => point.x)) + Math.max(...points.map((point) => point.x))) / 2
  const centerY = (Math.min(...points.map((point) => point.y)) + Math.max(...points.map((point) => point.y))) / 2
  const tracedOutline = coordinatePolygon(profile?.plateOutline)
  const visualOutline = tracedOutline
    ? tracedOutline.map((point) => ({ x: point.x + centerX, y: point.y + centerY }))
    : points.map((point) => ({ ...point }))
  const visualHoles = (profile?.plateHoles ?? [])
    .map((hole) => coordinatePolygon(hole))
    .filter((hole): hole is PrinterPlatePoint[] => hole !== null)
    .map((hole) => hole.map((point) => ({ x: point.x + centerX, y: point.y + centerY })))
  const height = Number(profile?.printableHeight)
  return {
    label: profile?.model ?? 'Generic 256mm printer',
    points,
    excludedAreas: excluded ? [excluded] : [],
    visualOutline,
    visualHoles,
    printableHeight: Number.isFinite(height) && height > 0 ? height : DEFAULT_PRINTABLE_HEIGHT,
  }
}

function pointOnSegment(point: PrinterPlatePoint, a: PrinterPlatePoint, b: PrinterPlatePoint): boolean {
  const cross = (point.y - a.y) * (b.x - a.x) - (point.x - a.x) * (b.y - a.y)
  if (Math.abs(cross) > 1e-6) return false
  const dot = (point.x - a.x) * (b.x - a.x) + (point.y - a.y) * (b.y - a.y)
  const lengthSq = (b.x - a.x) ** 2 + (b.y - a.y) ** 2
  return dot >= -1e-6 && dot <= lengthSq + 1e-6
}

function pointInPolygon(point: PrinterPlatePoint, points: readonly PrinterPlatePoint[]): boolean {
  let inside = false
  for (let index = 0, previous = points.length - 1; index < points.length; previous = index++) {
    const a = points[previous]
    const b = points[index]
    if (pointOnSegment(point, a, b)) return true
    const crosses = (a.y > point.y) !== (b.y > point.y) &&
      point.x < ((b.x - a.x) * (point.y - a.y)) / (b.y - a.y) + a.x
    if (crosses) inside = !inside
  }
  return inside
}

function orientation(a: PrinterPlatePoint, b: PrinterPlatePoint, c: PrinterPlatePoint): number {
  return Math.sign((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x))
}

function segmentsIntersect(
  a: PrinterPlatePoint,
  b: PrinterPlatePoint,
  c: PrinterPlatePoint,
  d: PrinterPlatePoint
): boolean {
  const abC = orientation(a, b, c)
  const abD = orientation(a, b, d)
  const cdA = orientation(c, d, a)
  const cdB = orientation(c, d, b)
  if (abC !== abD && cdA !== cdB) return true
  return (abC === 0 && pointOnSegment(c, a, b)) ||
    (abD === 0 && pointOnSegment(d, a, b)) ||
    (cdA === 0 && pointOnSegment(a, c, d)) ||
    (cdB === 0 && pointOnSegment(b, c, d))
}

function boundsCorners(bounds: PrinterPlateBounds): PrinterPlatePoint[] {
  return [
    { x: bounds.minX, y: bounds.minY },
    { x: bounds.maxX, y: bounds.minY },
    { x: bounds.maxX, y: bounds.maxY },
    { x: bounds.minX, y: bounds.maxY },
  ]
}

function polygonTouchesBounds(points: readonly PrinterPlatePoint[], bounds: PrinterPlateBounds): boolean {
  const corners = boundsCorners(bounds)
  if (corners.some((corner) => pointInPolygon(corner, points))) return true
  if (points.some((point) =>
    point.x >= bounds.minX && point.x <= bounds.maxX && point.y >= bounds.minY && point.y <= bounds.maxY
  )) return true
  for (let point = 0; point < points.length; point++) {
    const a = points[point]
    const b = points[(point + 1) % points.length]
    for (let edge = 0; edge < corners.length; edge++) {
      if (segmentsIntersect(a, b, corners[edge], corners[(edge + 1) % corners.length])) return true
    }
  }
  return false
}

/** Conservative AABB check against printable polygon, Z limit, and no-go regions. */
export function printerPlateFit(
  plate: PrinterBuildPlate,
  bounds: PrinterPlateBounds
): PrinterPlateFitReport {
  const finiteBounds = Object.values(bounds).every(Number.isFinite)
  if (!finiteBounds) {
    return { fits: false, outsideXY: true, outsideZ: true, belowPlate: false, intersectsExcludedArea: false }
  }
  const outsideXY = boundsCorners(bounds).some((corner) => !pointInPolygon(corner, plate.points))
  const belowPlate = bounds.minZ < -0.01
  const outsideZ = belowPlate || bounds.maxZ > plate.printableHeight + 0.01
  const intersectsExcludedArea = plate.excludedAreas.some((area) => polygonTouchesBounds(area, bounds))
  return {
    fits: !outsideXY && !outsideZ && !intersectsExcludedArea,
    outsideXY,
    outsideZ,
    belowPlate,
    intersectsExcludedArea,
  }
}

export function selectedPrinterExportProfile(
  id: string,
  custom: CustomPrinterProfileInput,
  source: PrinterExportProfile | null = null
): PrinterExportProfile | null {
  if (id === 'keep-source') return source
  if (id === 'custom') return customPrinterExportProfile(custom)
  return printerExportProfile(id)
}

export const printerProfile = printerExportProfile
export const customPrinterProfile = customPrinterExportProfile
export const sourcePrinterProfile = sourcePrinterExportProfile
export const selectedPrinterProfile = selectedPrinterExportProfile
