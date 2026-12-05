/** Browser downloads keep every model and image on this device. */
export async function saveBinaryFile(
  bytes: Uint8Array,
  suggestedName: string,
  mimeType: string,
  _filter?: { name: string; extensions: string[] },
): Promise<boolean> {
  const blob = new Blob([bytes as unknown as BlobPart], { type: mimeType })
  const url = URL.createObjectURL(blob)
  const anchor = document.createElement('a')
  anchor.href = url
  anchor.download = suggestedName
  anchor.style.display = 'none'
  document.body.appendChild(anchor)
  try { anchor.click() } finally {
    anchor.remove()
    setTimeout(() => URL.revokeObjectURL(url), 5000)
  }
  return true
}
