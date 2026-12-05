import type { VectorTextStyle } from '../../store.ts'

function escapeXml(value: string): string {
  return value.replace(/[&<>"']/g, (character) => ({
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&apos;',
  })[character]!)
}

export const DEFAULT_VECTOR_TEXT_STYLE: VectorTextStyle = {
  text: 'PaintMesh',
  fontFamily: 'sans-serif',
  fillColor: '#e02423',
  strokeColor: '#e02423',
  strokeWidth: 0,
  curved: false,
  curve: 35,
  knockout: false,
  effect: 'flat',
  effectDepthMm: 0.8,
}

/** Editable text remains SVG until final adaptive paint bake. */
export function buildTextDecalSvg(style: VectorTextStyle, baseColor = '#f2f0e8'): string {
  const text = escapeXml(style.text || 'Text')
  const fill = style.knockout ? baseColor : style.fillColor
  const stroke = style.strokeWidth > 0 ? style.strokeColor : 'none'
  const common = `fill="${escapeXml(fill)}" stroke="${escapeXml(stroke)}" stroke-width="${Math.max(0, style.strokeWidth)}" paint-order="stroke fill" font-family="${escapeXml(style.fontFamily)}" font-size="120" font-weight="700" text-anchor="middle"`
  const effect = style.effect === 'flat' ? '' : ` data-paintmesh-effect="${style.effect}" data-depth-mm="${Math.max(0.1, style.effectDepthMm)}"`
  const content = style.curved
    ? `<defs><path id="curve" d="M 30 150 Q 250 ${150 - Math.max(-100, Math.min(100, style.curve))} 470 150" /></defs><text ${common}${effect}><textPath href="#curve" startOffset="50%">${text}</textPath></text>`
    : `<text x="250" y="150" dominant-baseline="middle" ${common}${effect}>${text}</text>`
  return `<svg xmlns="http://www.w3.org/2000/svg" width="1000" height="320" viewBox="0 0 500 200">${content}</svg>`
}
