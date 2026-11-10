import { printerExportProfile, type PrinterExportProfile } from './profiles.js'

/** Bambu's importer selects its native project path from this compatibility marker.
 * Retain the actual producer separately; a generic Application value discards
 * project settings (including filament colors) in Bambu Studio 2.8.
 */
export const SLICER_PROJECT_APPLICATION = 'BambuStudio-02.04.00.00'

/** Self-contained machine dimensions and filament settings for an editable 3MF.
 * Uses the selected printer; never includes credentials or user machine G-code.
 */
export function slicerProjectSettings(colors: readonly string[], selected?: PrinterExportProfile | null): string {
  const printer = selected ?? printerExportProfile('bambu-a1-0.4')!
  const palette = colors.map(color => {
    if (!/^#[\da-f]{6}(?:[\da-f]{2})?$/i.test(color)) throw new Error('Choose a valid filament color.')
    return color.slice(0, 7).toUpperCase()
  })
  if (!palette.length) throw new Error('Choose at least one filament color.')
  const perFilament = (value: string) => palette.map(() => value)
  return JSON.stringify({
    printer_settings_id: printer.name,
    printer_model: printer.model,
    printer_variant: printer.variant,
    printer_structure: printer.printerStructure ?? 'i3',
    nozzle_diameter: printer.nozzleDiameter,
    printable_area: printer.printableArea ?? ['0x0', '256x0', '256x256', '0x256'],
    printable_height: printer.printableHeight ?? '256',
    bed_exclude_area: printer.bedExcludeArea ?? [],
    print_settings_id: printer.defaultPrintProfile ?? '',
    filament_colour: palette,
    filament_settings_id: perFilament('Generic PLA'),
    filament_type: perFilament('PLA'),
    filament_diameter: perFilament('1.75'),
    filament_is_support: perFilament('0'),
    filament_map: perFilament('1'),
    layer_height: '0.2',
    wall_loops: '2',
    sparse_infill_density: '15%',
  })
}
