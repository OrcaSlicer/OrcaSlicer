import type { AdaptivePaintNode, PaintState } from '../types.ts'

/**
 * Bambu Studio / PrusaSlicer TriangleSelector paint_color encoding.
 *
 * Verified against BambuStudio source:
 *  - TriangleSelector::serialize()            (TriangleSelector.cpp)
 *  - FacetsAnnotation::get_triangle_as_string (Model.cpp)
 *  - FacetsAnnotation::set_triangle_from_string
 *
 * Per triangle the state is a bitstream. Bits are packed into nibbles
 * LSB-first, and nibbles are PREPENDED to the hex string (so the last hex
 * char of the attribute holds the first bits of the stream).
 *
 * Leaf triangle (not split):
 *   2 bits: number of split sides = 0
 *   2 bits: state (filament index), values 0..2 directly
 *   state >= 3: the 2 state bits are 0b11 (marker), followed by 4-bit
 *   groups encoding state - 3 (each 0xF group adds 15, final group adds
 *   its value).
 *
 * Whole-triangle values therefore are:
 *   slot 1 -> '4', slot 2 -> '8', slot k>=3 -> hex(k-3) + 'C'
 */

/** Encode a whole-triangle filament assignment. slot is 1-based (extruder 1 = 1). */
export function encodeWholeTriangle(slot: number): string {
  if (!Number.isInteger(slot) || slot < 1 || slot > 32) {
    throw new Error(`filament slot out of range: ${slot}`)
  }
  const extended = slot - 3
  if (slot < 3) return (slot * 4).toString(16).toUpperCase()
  return extended < 15 ? extended.toString(16).toUpperCase() + 'C' : (extended - 15).toString(16).toUpperCase() + 'FC'

}

function appendLeafState(bits: boolean[], slot: number): void {
  if (!Number.isInteger(slot) || slot < 0 || slot > 32) {
    throw new Error(`filament slot out of range: ${slot}`)
  }
  bits.push(false, false) // unsplit leaf
  if (slot < 3) {
    bits.push((slot & 1) !== 0, (slot & 2) !== 0)
    return
  }
  bits.push(true, true)
  let extended = slot - 3
  do {
    const value = Math.min(extended, 15)
    for (let bit = 0; bit < 4; bit++) bits.push((value & (1 << bit)) !== 0)
    extended -= value
    if (value < 15) break
  } while (true)
}

function appendAdaptiveNode(bits: boolean[], node: AdaptivePaintNode): void {
  if (node.kind === 'leaf') {
    appendLeafState(bits, node.slot)
    return
  }
  // Full midpoint split: three split sides, special-side bits ignored.
  bits.push(true, true, false, false)
  // Prusa/Orca serializes children in reverse geometric order.
  for (let child = 3; child >= 0; child--) appendAdaptiveNode(bits, node.children[child])
}

/** Encode a recursive full-split paint tree into Orca/Bambu paint_color hex. */
export function encodeAdaptivePaint(tree: AdaptivePaintNode): string {
  const bits: boolean[] = []
  appendAdaptiveNode(bits, tree)
  while (bits.length % 4 !== 0) bits.push(false)
  let out = ''
  for (let offset = 0; offset < bits.length; offset += 4) {
    let nibble = 0
    for (let bit = 0; bit < 4; bit++) if (bits[offset + bit]) nibble |= 1 << bit
    out = nibble.toString(16).toUpperCase() + out
  }
  return out
}

/**
 * Decode a paint_color attribute value.
 * Returns a whole-triangle slot when the triangle is unsplit, or a
 * 'subdivided' state preserving the raw string when it encodes a split.
 */
export function decodePaintColor(raw: string): PaintState | null {
  const trimmed = raw.trim()
  if (trimmed.length === 0) return null

  // Reconstruct the bitstream: iterate hex chars in reverse, 4 bits each, LSB first.
  const bits: boolean[] = []
  for (let i = trimmed.length - 1; i >= 0; i--) {
    const dec = parseInt(trimmed[i], 16)
    if (Number.isNaN(dec)) return null
    for (let b = 0; b < 4; b++) bits.push((dec & (1 << b)) !== 0)
  }

  let pos = 0
  const read2 = () => {
    if (pos + 2 > bits.length) throw new Error('truncated paint_color')
    const v = (bits[pos] ? 1 : 0) | (bits[pos + 1] ? 2 : 0)
    pos += 2
    return v
  }
  const read4 = () => {
    if (pos + 4 > bits.length) throw new Error('truncated paint_color')
    let v = 0
    for (let b = 0; b < 4; b++) if (bits[pos + b]) v |= 1 << b
    pos += 4
    return v
  }

  let compatible = true
  const readNode = (): AdaptivePaintNode => {
    const splitSides = read2()
    if (splitSides !== 0) {
      const specialSide = read2()
      const decoded: AdaptivePaintNode[] = new Array(splitSides + 1)
      for (let child = splitSides; child >= 0; child--) decoded[child] = readNode()
      if (splitSides !== 3 || specialSide !== 0) {
        compatible = false
        return { kind: 'leaf', slot: 0 }
      }
      return {
        kind: 'split',
        children: decoded as [AdaptivePaintNode, AdaptivePaintNode, AdaptivePaintNode, AdaptivePaintNode],
      }
    }
    let state = read2()
    if (state === 3) {
      for (;;) {
        const value = read4()
        state += value
        if (value !== 15) break
      }
    }
    return { kind: 'leaf', slot: state }
  }

  try {
    const tree = readNode()
    if (!compatible) return { kind: 'subdivided', raw: trimmed }
    if (tree.kind === 'leaf') return { kind: 'whole', slot: tree.slot }
    return { kind: 'adaptive', tree }
  } catch {
    return { kind: 'subdivided', raw: trimmed }
  }
}
