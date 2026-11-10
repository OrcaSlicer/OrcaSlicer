import { validateModelFileSize } from './import-limits.ts'
import { parseStl } from './stl.ts'
import { parse3MF } from './threemf/parse.ts'
import { documentFromGeometry } from './threemf/skeleton.ts'
import type { Document3MF } from './types.ts'

/** Validate and parse one supported model file into PaintMesh's document model. */
export async function parseModelFile(file: File): Promise<Document3MF> {
  validateModelFileSize(file.size)
  const buffer = await file.arrayBuffer()
  if (/\.stl$/i.test(file.name)) {
    const geometry = parseStl(buffer)
    return documentFromGeometry(file.name, geometry.positions, geometry.indices)
  }
  if (/\.3mf$/i.test(file.name)) return parse3MF(buffer, file.name)
  throw new Error('Unsupported file type — open a .3mf or .stl file')
}
