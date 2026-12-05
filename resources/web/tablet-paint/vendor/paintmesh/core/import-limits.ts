export const MAX_MODEL_FILE_BYTES = 256 * 1024 * 1024
export const MAX_IMAGE_FILE_BYTES = 64 * 1024 * 1024
export const MAX_IMAGE_PIXELS = 64_000_000
export const MAX_ARCHIVE_ENTRIES = 4096
export const MAX_ARCHIVE_EXPANDED_BYTES = 768 * 1024 * 1024
export const MAX_ARCHIVE_ENTRY_BYTES = 512 * 1024 * 1024
export const MAX_MESH_VERTICES = 8_000_000
export const MAX_MESH_TRIANGLES = 8_000_000
export const MAX_MODEL_OBJECTS = 100_000
export const MAX_MODEL_INSTANCES = 100_000

function megabytes(bytes: number): number {
  return Math.round(bytes / (1024 * 1024))
}

export function validateModelFileSize(bytes: number): void {
  if (!Number.isSafeInteger(bytes) || bytes < 0) throw new Error('Model file size is invalid')
  if (bytes > MAX_MODEL_FILE_BYTES) {
    throw new Error(`Model is too large. Maximum compressed file size is ${megabytes(MAX_MODEL_FILE_BYTES)} MB.`)
  }
}

export function validateImageFileSize(bytes: number): void {
  if (!Number.isSafeInteger(bytes) || bytes < 0) throw new Error('Image file size is invalid')
  if (bytes > MAX_IMAGE_FILE_BYTES) {
    throw new Error(`Image is too large. Maximum file size is ${megabytes(MAX_IMAGE_FILE_BYTES)} MB.`)
  }
}

export function validateImageDimensions(width: number, height: number): void {
  if (!Number.isFinite(width) || !Number.isFinite(height) || width <= 0 || height <= 0) {
    throw new Error('Image has invalid dimensions')
  }
  if (width * height > MAX_IMAGE_PIXELS) {
    throw new Error(`Image is too large after decoding. Maximum is ${MAX_IMAGE_PIXELS.toLocaleString()} pixels.`)
  }
}

export function createArchiveEntryGuard(): (entry: { originalSize: number }) => boolean {
  let entries = 0
  let expandedBytes = 0
  return (entry) => {
    entries += 1
    expandedBytes += entry.originalSize
    if (entries > MAX_ARCHIVE_ENTRIES) {
      throw new Error(`3MF contains more than ${MAX_ARCHIVE_ENTRIES.toLocaleString()} archive entries`)
    }
    if (!Number.isSafeInteger(entry.originalSize) || entry.originalSize < 0) {
      throw new Error('3MF contains an archive entry with an invalid size')
    }
    if (entry.originalSize > MAX_ARCHIVE_ENTRY_BYTES) {
      throw new Error('3MF contains an archive entry that is too large')
    }
    if (!Number.isSafeInteger(expandedBytes) || expandedBytes > MAX_ARCHIVE_EXPANDED_BYTES) {
      throw new Error('3MF expands beyond the safe memory limit')
    }
    return true
  }
}
