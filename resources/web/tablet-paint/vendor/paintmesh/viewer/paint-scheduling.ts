export interface PaintSample {
  x: number
  y: number
  pressure: number
}

export const PAINT_FRAME_BUDGET_MS = 12
export const MAX_PAINT_STAMPS_PER_FRAME = 2

/** Add continuous circle stamps for one pointer segment. */
export function enqueuePaintSegment(
  queue: PaintSample[],
  from: PaintSample,
  to: PaintSample,
  spacing: number,
  maxSegmentStamps: number
): void {
  const dx = to.x - from.x
  const dy = to.y - from.y
  const distance = Math.hypot(dx, dy)
  const steps = Math.min(Math.max(1, Math.ceil(distance / Math.max(spacing, 1))), maxSegmentStamps)
  for (let index = 1; index <= steps; index++) {
    const amount = index / steps
    queue.push({
      x: from.x + dx * amount,
      y: from.y + dy * amount,
      pressure: from.pressure + (to.pressure - from.pressure) * amount,
    })
  }
}

/**
 * Run bounded paint work. First stamp always runs; slow dense-mesh stamps
 * consume later frames instead of freezing one frame for seconds.
 */
export function drainPaintFrame(
  queue: PaintSample[],
  paint: (sample: PaintSample) => void,
  now: () => number = () => performance.now(),
  budgetMs = PAINT_FRAME_BUDGET_MS,
  maxStamps = MAX_PAINT_STAMPS_PER_FRAME
): number {
  const started = now()
  let processed = 0
  while (processed < queue.length) {
    paint(queue[processed])
    processed++
    if (processed >= maxStamps || now() - started >= budgetMs) break
  }
  if (processed > 0) queue.splice(0, processed)
  return processed
}
