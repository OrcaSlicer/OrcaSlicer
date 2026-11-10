<script setup lang="ts">
import { computed, onBeforeUnmount, ref } from 'vue'
import { store, type ImageScreenPoint } from '../store.ts'

const emit = defineEmits<{
  (e: 'edit-start'): void
  (e: 'edit-end'): void
}>()

type DragMode = 'move' | 'scale' | 'rotate' | 'anchor'

interface DragState {
  mode: DragMode
  pointerId: number
  startX: number
  startY: number
  startOffsetX: number
  startOffsetY: number
  startScale: number
  startRotation: number
  centerX: number
  centerY: number
  startDistance: number
  startAngle: number
  rightX: number
  rightY: number
  upX: number
  upY: number
  pixelsPerBaseRight: number
  pixelsPerBaseUp: number
  cornerIndex: number
  startAnchors: NonNullable<typeof store.imageOverlays[number]['surfaceAnchors']> | null
}

let drag: DragState | null = null
const controls = ref<HTMLElement | null>(null)

const active = computed(() =>
  store.imageOverlays.find((overlay) => overlay.id === store.activeImageOverlayId)
)
const activeSet = computed(() =>
  store.imageLayerSets.find((set) => set.id === active.value?.setId)
)
const screenFrame = computed(() =>
  active.value ? store.imageScreenFrames[active.value.id] : undefined
)
const shown = computed(
  () => store.imageHandlesVisible && active.value?.visible && !active.value?.locked &&
    (activeSet.value?.visible ?? true)
)
const polygonPoints = computed(() =>
  screenFrame.value?.corners.map((corner) => `${corner.x},${corner.y}`).join(' ') ?? ''
)
const rotationHandle = computed<ImageScreenPoint | null>(() => {
  const current = screenFrame.value
  if (!current) return null
  const top = {
    x: (current.corners[0].x + current.corners[1].x) / 2,
    y: (current.corners[0].y + current.corners[1].y) / 2,
  }
  const dx = top.x - current.center.x
  const dy = top.y - current.center.y
  const length = Math.max(Math.hypot(dx, dy), 1)
  return { x: top.x + dx / length * 34, y: top.y + dy / length * 34 }
})

function finite(value: number, fallback: number): number {
  return Number.isFinite(value) ? value : fallback
}

function startDrag(mode: DragMode, event: PointerEvent, cornerIndex = -1): void {
  const overlay = active.value
  const current = screenFrame.value
  const controlsRect = controls.value?.getBoundingClientRect()
  if (!overlay || !current || !controlsRect) return
  event.preventDefault()
  event.stopPropagation()
  emit('edit-start')
  const [topLeft, topRight, , bottomLeft] = current.corners
  const rightDx = topRight.x - topLeft.x
  const rightDy = topRight.y - topLeft.y
  const upDx = topLeft.x - bottomLeft.x
  const upDy = topLeft.y - bottomLeft.y
  const width = Math.max(Math.hypot(rightDx, rightDy), 1)
  const height = Math.max(Math.hypot(upDx, upDy), 1)
  const scale = Math.max(finite(overlay.scale, 1), 0.1)
  const aspect = Math.min(Math.max(finite(overlay.aspectRatio, 1), 0.2), 5)
  const centerX = controlsRect.left + current.center.x
  const centerY = controlsRect.top + current.center.y
  drag = {
    mode,
    pointerId: event.pointerId,
    startX: event.clientX,
    startY: event.clientY,
    startOffsetX: finite(overlay.offsetX, 0),
    startOffsetY: finite(overlay.offsetY, 0),
    startScale: scale,
    startRotation: finite(overlay.rotationDeg, 0),
    centerX,
    centerY,
    startDistance: Math.max(Math.hypot(event.clientX - centerX, event.clientY - centerY), 1),
    startAngle: Math.atan2(event.clientY - centerY, event.clientX - centerX),
    rightX: rightDx / width,
    rightY: rightDy / width,
    upX: upDx / height,
    upY: upDy / height,
    pixelsPerBaseRight: width / scale,
    pixelsPerBaseUp: height * aspect / scale,
    cornerIndex,
    startAnchors: overlay.surfaceAnchors?.map((point) => ({ ...point })) as DragState['startAnchors'] ?? null,
  }
  window.addEventListener('pointermove', onPointerMove)
  window.addEventListener('pointerup', finishDrag)
  window.addEventListener('pointercancel', finishDrag)
}

function onPointerMove(event: PointerEvent): void {
  const overlay = active.value
  if (!drag || !overlay || event.pointerId !== drag.pointerId) return
  event.preventDefault()
  const dx = event.clientX - drag.startX
  const dy = event.clientY - drag.startY
  const surface = overlay.mapping === 'surface' && drag.startAnchors
  const alongRight = dx * drag.rightX + dy * drag.rightY
  const alongUp = dx * drag.upX + dy * drag.upY
  const worldRight = alongRight / drag.pixelsPerBaseRight * overlay.projector.size
  const worldUp = alongUp / drag.pixelsPerBaseUp * overlay.projector.size
  const translated = (point: { x: number; y: number; z: number }) => ({
    x: point.x + overlay.projector.right.x * worldRight + overlay.projector.up.x * worldUp,
    y: point.y + overlay.projector.right.y * worldRight + overlay.projector.up.y * worldUp,
    z: point.z + overlay.projector.right.z * worldRight + overlay.projector.up.z * worldUp,
  })
  if (surface && drag.mode === 'anchor' && drag.cornerIndex >= 0) {
    const candidate = translated(drag.startAnchors![drag.cornerIndex])
    if (overlay.surfacePreserveAspect !== false) {
      const oppositeIndex = (drag.cornerIndex + 2) % 4
      const opposite = drag.startAnchors![oppositeIndex]
      const distance = (a: typeof opposite, b: typeof opposite) => Math.hypot(a.x - b.x, a.y - b.y, a.z - b.z)
      const factor = Math.min(8, Math.max(0.1,
        distance(candidate, opposite) / Math.max(distance(drag.startAnchors![drag.cornerIndex], opposite), 1e-6)
      ))
      overlay.surfaceAnchors = drag.startAnchors!.map((point) => ({
        x: opposite.x + (point.x - opposite.x) * factor,
        y: opposite.y + (point.y - opposite.y) * factor,
        z: opposite.z + (point.z - opposite.z) * factor,
      })) as typeof overlay.surfaceAnchors
    } else {
      overlay.surfaceAnchors![drag.cornerIndex] = candidate
    }
    return
  }
  if (drag.mode === 'move') {
    if (surface) {
      overlay.surfaceAnchors = drag.startAnchors!.map(translated) as typeof overlay.surfaceAnchors
      return
    }
    overlay.offsetX = drag.startOffsetX + alongRight / drag.pixelsPerBaseRight
    overlay.offsetY = drag.startOffsetY + alongUp / drag.pixelsPerBaseUp
    return
  }
  if (drag.mode === 'scale') {
    const distance = Math.hypot(event.clientX - drag.centerX, event.clientY - drag.centerY)
    overlay.scale = Math.min(Math.max(drag.startScale * distance / drag.startDistance, 0.1), 8)
    return
  }
  const angle = Math.atan2(event.clientY - drag.centerY, event.clientX - drag.centerX)
  let delta = angle - drag.startAngle
  if (delta > Math.PI) delta -= Math.PI * 2
  if (delta < -Math.PI) delta += Math.PI * 2
  let degrees = drag.startRotation - delta * 180 / Math.PI
  if (event.shiftKey) degrees = Math.round(degrees / 15) * 15
  if (surface) {
    const radians = (-delta * 180 / Math.PI + (event.shiftKey ? Math.round(delta * 180 / Math.PI / 15) * 15 + delta * 180 / Math.PI : 0)) * Math.PI / 180
    const cos = Math.cos(radians)
    const sin = Math.sin(radians)
    const center = drag.startAnchors!.reduce((sum, point) => ({
      x: sum.x + point.x / 4, y: sum.y + point.y / 4, z: sum.z + point.z / 4,
    }), { x: 0, y: 0, z: 0 })
    overlay.surfaceAnchors = drag.startAnchors!.map((point) => {
      const relative = { x: point.x - center.x, y: point.y - center.y, z: point.z - center.z }
      const right = relative.x * overlay.projector.right.x + relative.y * overlay.projector.right.y + relative.z * overlay.projector.right.z
      const up = relative.x * overlay.projector.up.x + relative.y * overlay.projector.up.y + relative.z * overlay.projector.up.z
      const depth = relative.x * overlay.projector.direction.x + relative.y * overlay.projector.direction.y + relative.z * overlay.projector.direction.z
      const nr = right * cos - up * sin
      const nu = right * sin + up * cos
      return {
        x: center.x + overlay.projector.right.x * nr + overlay.projector.up.x * nu + overlay.projector.direction.x * depth,
        y: center.y + overlay.projector.right.y * nr + overlay.projector.up.y * nu + overlay.projector.direction.y * depth,
        z: center.z + overlay.projector.right.z * nr + overlay.projector.up.z * nu + overlay.projector.direction.z * depth,
      }
    }) as typeof overlay.surfaceAnchors
    return
  }
  overlay.rotationDeg = Math.round(degrees * 10) / 10
}

function finishDrag(event: PointerEvent): void {
  if (!drag || event.pointerId !== drag.pointerId) return
  drag = null
  window.removeEventListener('pointermove', onPointerMove)
  window.removeEventListener('pointerup', finishDrag)
  window.removeEventListener('pointercancel', finishDrag)
  emit('edit-end')
}

onBeforeUnmount(() => {
  window.removeEventListener('pointermove', onPointerMove)
  window.removeEventListener('pointerup', finishDrag)
  window.removeEventListener('pointercancel', finishDrag)
})
</script>

<template>
  <div ref="controls" v-if="active && shown && screenFrame && rotationHandle" class="image-canvas-controls" aria-label="Image controls">
    <svg class="image-projector-outline" aria-hidden="true">
      <polygon
        :points="polygonPoints"
        class="image-projector-hit"
        @pointerdown="startDrag('move', $event)"
      />
      <polygon :points="polygonPoints" class="image-projector-border" />
      <line
        :x1="(screenFrame.corners[0].x + screenFrame.corners[1].x) / 2"
        :y1="(screenFrame.corners[0].y + screenFrame.corners[1].y) / 2"
        :x2="rotationHandle.x"
        :y2="rotationHandle.y"
        class="image-rotate-stem"
      />
    </svg>
    <button
      v-for="(corner, index) in screenFrame.corners"
      :key="index"
      type="button"
      class="image-scale-handle"
      :style="{ left: `${corner.x}px`, top: `${corner.y}px` }"
      aria-label="Resize image"
      @pointerdown="startDrag(active.mapping === 'surface' ? 'anchor' : 'scale', $event, index)"
    />
    <button
      type="button"
      class="image-rotate-handle"
      :style="{ left: `${rotationHandle.x}px`, top: `${rotationHandle.y}px` }"
      aria-label="Rotate image"
      title="Drag to rotate · Shift snaps 15°"
      @pointerdown="startDrag('rotate', $event)"
    />
  </div>
</template>
