const BLOCKED_ELEMENTS = new Set(['script', 'foreignobject', 'iframe', 'object', 'embed', 'audio', 'video'])
const URL_ATTRIBUTES = new Set(['href', 'xlink:href', 'src'])

function safeReference(value: string): boolean {
  const normalized = value.trim().replace(/^['"]|['"]$/g, '')
  return normalized.startsWith('#') || /^data:image\/(?:avif|gif|jpeg|png|webp);base64,/i.test(normalized)
}

function unsafeStyle(value: string): boolean {
  if (/@import|expression\s*\(/i.test(value)) return true
  const urls = value.match(/url\(([^)]*)\)/gi) ?? []
  return urls.some((entry) => !safeReference(entry.slice(4, -1)))
}

/** Remove active content and network-capable references from an imported SVG. */
export function sanitizeSvgSource(source: string): string {
  if (/<!doctype|<\?xml-stylesheet/i.test(source)) {
    throw new Error('SVG document types and external stylesheets are not supported')
  }
  const parsed = new DOMParser().parseFromString(source, 'image/svg+xml')
  if (parsed.querySelector('parsererror') || parsed.documentElement.localName.toLowerCase() !== 'svg') {
    throw new Error('Could not parse SVG image')
  }
  for (const element of parsed.querySelectorAll('*')) {
    if (element.localName.toLowerCase() === 'style' && unsafeStyle(element.textContent ?? '')) {
      element.remove()
      continue
    }
    if (BLOCKED_ELEMENTS.has(element.localName.toLowerCase())) {
      element.remove()
      continue
    }
    for (const attribute of [...element.attributes]) {
      const name = attribute.name.toLowerCase()
      if (name.startsWith('on') || name === 'xml:base') {
        element.removeAttribute(attribute.name)
        continue
      }
      if (URL_ATTRIBUTES.has(name) && !safeReference(attribute.value)) {
        element.removeAttribute(attribute.name)
        continue
      }
      if (unsafeStyle(attribute.value)) element.removeAttribute(attribute.name)
    }
  }
  return new XMLSerializer().serializeToString(parsed.documentElement)
}
