<script setup lang="ts">
import { computed, ref, watch } from 'vue'

const props = withDefaults(defineProps<{
  modelValue: string
  swatches?: string[]
}>(), {
  swatches: () => [],
})

const emit = defineEmits<{
  (e: 'update:modelValue', value: string): void
  (e: 'commit', value: string, previousValue: string): void
}>()

const disc = ref<HTMLElement | null>(null)
const hue = ref(0)
const saturation = ref(0)
const brightness = ref(1)
const previousColor = ref(props.modelValue)
const hexDraft = ref(props.modelValue.toUpperCase())
let dragging = false

const innerStyle = computed(() => ({
  background: `linear-gradient(to top, #000 0%, transparent 100%), linear-gradient(to right, #fff 0%, hsl(${hue.value} 100% 50%) 100%)`,
}))

const svReticleStyle = computed(() => ({
  left: `${saturation.value * 100}%`,
  top: `${(1 - brightness.value) * 100}%`,
  background: currentColor.value,
}))

const currentColor = computed(() => hsvToHex(hue.value, saturation.value, brightness.value))
const rgb = computed(() => hexToRgb(currentColor.value))

watch(
  () => props.modelValue,
  (value) => {
    const normalized = normalizeHex(value)
    if (!normalized) return
    const next = rgbToHsv(hexToRgb(normalized))
    hue.value = next.h
    saturation.value = next.s
    brightness.value = next.v
    hexDraft.value = normalized.toUpperCase()
  },
  { immediate: true }
)

function beginDrag(event: PointerEvent): void {
  if (!disc.value) return
  dragging = true
  previousColor.value = props.modelValue
  disc.value.setPointerCapture(event.pointerId)
  updateFromPointer(event)
}

function moveDrag(event: PointerEvent): void {
  if (dragging) updateFromPointer(event)
}

function endDrag(event: PointerEvent): void {
  if (!dragging) return
  disc.value?.releasePointerCapture(event.pointerId)
  dragging = false
  const value = currentColor.value
  // Color-field moves stay local. Recoloring a dense model happens once, after
  // selection ends, instead of once per high-rate pointer event.
  emit('update:modelValue', value)
  emit('commit', value, previousColor.value)
}

function updateFromPointer(event: PointerEvent): void {
  if (!disc.value || !dragging) return
  const rect = disc.value.getBoundingClientRect()
  saturation.value = clamp((event.clientX - rect.left) / rect.width)
  brightness.value = clamp(1 - (event.clientY - rect.top) / rect.height)
  publishColor()
}

function commitHue(): void {
  previousColor.value = props.modelValue
  emit('update:modelValue', currentColor.value)
  emit('commit', currentColor.value, previousColor.value)
}

function publishColor(): void {
  const value = currentColor.value
  hexDraft.value = value.toUpperCase()
}

function applyHex(): void {
  const normalized = normalizeHex(hexDraft.value)
  if (!normalized) {
    hexDraft.value = props.modelValue.toUpperCase()
    return
  }
  previousColor.value = props.modelValue
  emit('update:modelValue', normalized)
  emit('commit', normalized, previousColor.value)
}

function chooseColor(value: string): void {
  const normalized = normalizeHex(value)
  if (!normalized) return
  previousColor.value = props.modelValue
  emit('update:modelValue', normalized)
  emit('commit', normalized, previousColor.value)
}

function normalizeHex(value: string): string | null {
  const raw = value.trim().replace(/^#/, '')
  if (/^[0-9a-f]{3}$/i.test(raw)) {
    return `#${raw.split('').map((part) => part + part).join('')}`.toLowerCase()
  }
  return /^[0-9a-f]{6}$/i.test(raw) ? `#${raw.toLowerCase()}` : null
}

function hexToRgb(value: string): { r: number; g: number; b: number } {
  const normalized = normalizeHex(value) ?? '#ffffff'
  return {
    r: Number.parseInt(normalized.slice(1, 3), 16),
    g: Number.parseInt(normalized.slice(3, 5), 16),
    b: Number.parseInt(normalized.slice(5, 7), 16),
  }
}

function rgbToHsv({ r, g, b }: { r: number; g: number; b: number }): { h: number; s: number; v: number } {
  const rr = r / 255
  const gg = g / 255
  const bb = b / 255
  const max = Math.max(rr, gg, bb)
  const min = Math.min(rr, gg, bb)
  const delta = max - min
  let h = 0

  if (delta > 0) {
    if (max === rr) h = 60 * (((gg - bb) / delta) % 6)
    else if (max === gg) h = 60 * ((bb - rr) / delta + 2)
    else h = 60 * ((rr - gg) / delta + 4)
  }

  return {
    h: (h + 360) % 360,
    s: max === 0 ? 0 : delta / max,
    v: max,
  }
}

function hsvToHex(h: number, s: number, v: number): string {
  const chroma = v * s
  const section = h / 60
  const x = chroma * (1 - Math.abs(section % 2 - 1))
  const m = v - chroma
  let rr = 0
  let gg = 0
  let bb = 0

  if (section < 1) [rr, gg] = [chroma, x]
  else if (section < 2) [rr, gg] = [x, chroma]
  else if (section < 3) [gg, bb] = [chroma, x]
  else if (section < 4) [gg, bb] = [x, chroma]
  else if (section < 5) [rr, bb] = [x, chroma]
  else [rr, bb] = [chroma, x]

  return `#${[rr, gg, bb]
    .map((channel) => Math.round((channel + m) * 255).toString(16).padStart(2, '0'))
    .join('')}`
}

function clamp(value: number): number {
  return Math.max(0, Math.min(1, value))
}
</script>

<template>
  <section class="color-picker" aria-label="Color picker">
    <div class="color-picker-head">
      <strong>Color</strong>
      <button class="color-previous" type="button" title="Restore previous color" @click="chooseColor(previousColor)">
        <span :style="{ background: previousColor }" />Previous
      </button>
    </div>

    <div
      ref="disc"
      class="color-disc"
      :style="innerStyle"
      aria-label="Saturation and brightness"
      @pointerdown.prevent="beginDrag"
      @pointermove.prevent="moveDrag"
      @pointerup.prevent="endDrag"
      @pointercancel.prevent="endDrag"
    >
      <span class="color-sv-reticle" :style="svReticleStyle" />
    </div>
    <label class="color-hue">
      <span class="sr-only">Hue</span>
      <input v-model.number="hue" type="range" min="0" max="360" step="1" aria-label="Hue" @input="publishColor" @change="commitHue" />
    </label>

    <div class="color-values">
      <label>
        <span>Hex</span>
        <input v-model="hexDraft" maxlength="7" spellcheck="false" @change="applyHex" @keydown.enter.prevent="applyHex" />
      </label>
      <span>R {{ rgb.r }}</span>
      <span>G {{ rgb.g }}</span>
      <span>B {{ rgb.b }}</span>
    </div>

    <div v-if="swatches.length" class="color-swatches" aria-label="Filament colors">
      <button
        v-for="(color, index) in swatches"
        :key="`${color}-${index}`"
        type="button"
        :aria-label="`Use recent color ${color}`"
        :title="`Use recent color ${color}`"
        @click="chooseColor(color)"
      ><span :style="{ background: color }" /></button>
    </div>
  </section>
</template>

<style scoped>
.color-picker { display:grid; gap:8px; padding:12px 0 0; border-top:1px solid var(--border) }
.color-picker-head { display:flex; align-items:center; justify-content:space-between; min-height:32px }
.color-picker-head strong { color:var(--text-1); font:500 13px var(--font-sans) }
.color-previous { display:inline-flex; align-items:center; gap:6px; padding:4px 0 4px 8px; border:0; background:transparent; color:var(--text-2); font:12px var(--font-sans); cursor:pointer }
.color-previous span { width:16px; height:16px; border:1px solid var(--control-border); border-radius:var(--r-sm) }
.color-previous:hover { color:var(--text-1) }
.color-disc { position:relative; width:100%; height:120px; border:1px solid var(--control-border); border-radius:var(--r-sm); touch-action:none; cursor:crosshair }
.color-sv-reticle { position:absolute; z-index:2; width:12px; height:12px; border:2px solid white; border-radius:50%; box-shadow:0 1px 3px var(--scrim); transform:translate(-50%,-50%); pointer-events:none }
.color-hue { display:flex; align-items:center; min-height:32px }
.color-hue input { appearance:none; width:100%; height:12px; margin:0; padding:0; border:1px solid var(--control-border); border-radius:var(--r-sm); background:linear-gradient(to right,#f00,#ff0,#0f0,#0ff,#00f,#f0f,#f00); cursor:pointer; }
.color-hue input::-webkit-slider-thumb { appearance:none; width:10px; height:22px; border:2px solid white; border-radius:2px; background:var(--surface); box-shadow:0 1px 3px var(--scrim) }
.color-hue input::-moz-range-thumb { width:6px; height:18px; border:2px solid white; border-radius:2px; background:var(--surface) }
.color-values { display:flex; align-items:center; gap:8px }
.color-values label { display:flex; align-items:center; gap:8px; flex:1; color:var(--text-2); font:12px var(--font-sans) }
.color-values input { width:100%; min-width:0; padding:0 8px; border:1px solid var(--control-border); border-radius:var(--r-sm); background:var(--inset); color:var(--text-1); font:12px var(--font-mono); text-transform:uppercase }
.color-values>span { color:var(--text-2); font:11px var(--font-mono); white-space:nowrap }
.color-values>span:first-of-type { margin-left:auto }
.color-swatches { display:flex; flex-wrap:wrap; gap:2px }
.color-swatches button { display:grid; place-items:center; width:32px; height:32px; padding:0; border:0; border-radius:var(--r-sm); background:transparent; cursor:pointer }
.color-swatches button:hover { background:var(--hover) }
.color-swatches button span { width:22px; height:22px; border:1px solid var(--control-border); border-radius:var(--r-sm) }
.sr-only { position:absolute; width:1px; height:1px; overflow:hidden; clip-path:inset(50%); white-space:nowrap }
@media(max-width:720px) { .color-hue { min-height:44px } .color-swatches button { width:44px; height:44px } .color-previous { min-height:44px } .color-values { flex-wrap:wrap; column-gap:12px } .color-values label { flex-basis:100% } .color-values>span:first-of-type { margin-left:0 } }
</style>
