<script setup lang="ts">
import { computed, ref } from 'vue'
import {
  compassOrbitDelta,
  viewCubeGeometry,
  type CameraViewFrame,
  type ViewDirection,
} from '../core/view-compass.ts'

const props = defineProps<{ frame: CameraViewFrame }>()
const emit = defineEmits<{
  (e: 'orient', direction: ViewDirection): void
  (e: 'orbit', azimuth: number, elevation: number): void
}>()

const geometry = computed(() => viewCubeGeometry(props.frame))

const dragging = ref(false)
let pointerId = -1
let lastX = 0
let lastY = 0
let travel = 0
let pressedDirection: ViewDirection | null = null

function onZonePointerDown(direction: ViewDirection): void {
  pressedDirection = direction
}

function onPointerDown(event: PointerEvent): void {
  if (event.button !== 0) return
  if (!(event.target as Element).closest('.compass-zone')) pressedDirection = null
  pointerId = event.pointerId
  lastX = event.clientX
  lastY = event.clientY
  travel = 0
  dragging.value = true
  ;(event.currentTarget as SVGElement).setPointerCapture(event.pointerId)
  event.preventDefault()
}

function onPointerMove(event: PointerEvent): void {
  if (!dragging.value || event.pointerId !== pointerId) return
  const dx = event.clientX - lastX
  const dy = event.clientY - lastY
  lastX = event.clientX
  lastY = event.clientY
  travel += Math.hypot(dx, dy)
  if (dx === 0 && dy === 0) return
  const delta = compassOrbitDelta(dx, dy, 112)
  emit('orbit', delta.azimuth, delta.elevation)
  event.preventDefault()
}

function onPointerUp(event: PointerEvent): void {
  if (event.pointerId !== pointerId) return
  const snap = event.type !== 'pointercancel' && travel <= 4 ? pressedDirection : null
  dragging.value = false
  pointerId = -1
  pressedDirection = null
  const target = event.currentTarget as SVGElement
  if (target.hasPointerCapture(event.pointerId)) target.releasePointerCapture(event.pointerId)
  if (snap) orient(snap)
}

function orient(direction: ViewDirection): void {
  emit('orient', direction)
}

function onKey(event: KeyboardEvent, direction: ViewDirection): void {
  if (event.key !== 'Enter' && event.key !== ' ') return
  event.preventDefault()
  orient(direction)
}

function onZoneClick(event: MouseEvent, direction: ViewDirection): void {
  // Pointer release already snapped. Keep keyboard/assistive/programmatic click support.
  if (event.detail === 0) orient(direction)
}
</script>

<template>
  <nav class="view-compass" :class="{ dragging }" aria-label="Camera orientation cube">
    <svg
      viewBox="0 0 120 108"
      role="application"
      aria-label="Drag to orbit. Click face, edge, or corner to snap view."
      @pointerdown="onPointerDown"
      @pointermove="onPointerMove"
      @pointerup="onPointerUp"
      @pointercancel="onPointerUp"
    >
      <rect class="compass-drag-surface" width="120" height="108" rx="3" />

      <g class="compass-axes" aria-hidden="true">
        <template v-for="axis in geometry.axes" :key="axis.id">
          <path :class="`axis-${axis.id}`" :d="axis.path" />
          <text :class="`axis-${axis.id}`" :x="axis.labelX" :y="axis.labelY">{{ axis.label }}</text>
        </template>
      </g>

      <g
        v-for="face in geometry.faces"
        :key="face.id"
        class="compass-zone compass-face"
        :class="face.id"
        role="button"
        tabindex="0"
        :aria-label="`${face.label} view`"
        @pointerdown="onZonePointerDown(face.normal)"
        @click.stop="onZoneClick($event, face.normal)"
        @keydown="onKey($event, face.normal)"
      >
        <polygon :points="face.points" />
        <text :x="face.labelX" :y="face.labelY">{{ face.label }}</text>
      </g>

      <g
        v-for="edge in geometry.edges"
        :key="edge.key"
        class="compass-zone compass-edge"
        role="button"
        tabindex="0"
        :aria-label="edge.label"
        @pointerdown="onZonePointerDown(edge.direction)"
        @click.stop="onZoneClick($event, edge.direction)"
        @keydown="onKey($event, edge.direction)"
      >
        <path class="hit" :d="`M${edge.a.x} ${edge.a.y} L${edge.b.x} ${edge.b.y}`" />
        <path class="line" :d="`M${edge.a.x} ${edge.a.y} L${edge.b.x} ${edge.b.y}`" />
      </g>

      <g
        v-for="corner in geometry.corners"
        :key="corner.key"
        class="compass-zone compass-corner"
        role="button"
        tabindex="0"
        :aria-label="corner.label"
        @pointerdown="onZonePointerDown(corner.direction)"
        @click.stop="onZoneClick($event, corner.direction)"
        @keydown="onKey($event, corner.direction)"
      >
        <circle class="hit" :cx="corner.point.x" :cy="corner.point.y" r="6.5" />
        <circle class="dot" :cx="corner.point.x" :cy="corner.point.y" r="1.8" />
      </g>
    </svg>
  </nav>
</template>
