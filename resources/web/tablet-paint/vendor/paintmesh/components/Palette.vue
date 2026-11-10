<script setup lang="ts">
import { computed, onUnmounted, ref } from 'vue'
import ColorDiscPicker from './ColorDiscPicker.vue'
import { MAX_SLOTS, store, type FilamentSlot } from '../store.ts'

const props = defineProps<{
  replaceSlot: (from: number, to: number) => void
  addSlot: (color: string) => void
  removeLastSlot: () => boolean
  commitSlotEdit: (label: string, before: FilamentSlot[]) => void
}>()

const emit = defineEmits<{
  (e: 'isolate', slot: number | null): void
}>()

const replaceFrom = ref(1)
const replaceTo = ref(2)
const recentColors = ref<string[]>(store.palette.map((slot) => slot.color))
let labelEditBefore: FilamentSlot[] | null = null
const activeColor = computed({
  get: () => store.palette[store.activeSlot - 1]?.color ?? '#ffffff',
  set: (color: string) => {
    const slot = store.palette[store.activeSlot - 1]
    if (slot) slot.color = color
  },
})

function rememberColor(color: string): void {
  recentColors.value = [color, ...recentColors.value.filter((item) => item.toLowerCase() !== color.toLowerCase())].slice(0, 8)
}

function addSlot(): void {
  if (store.palette.length >= MAX_SLOTS) return
  const defaults = ['#ff8c1a', '#12b5cb', '#a64ca6', '#7d7d7d', '#111111', '#ffffff']
  const color = defaults[(store.palette.length - 4 + defaults.length) % defaults.length]
  props.addSlot(color)
}

function removeSlot(): void {
  if (store.palette.length <= 1) return
  if (!props.removeLastSlot()) return
  if (store.activeSlot > store.palette.length) store.activeSlot = store.palette.length
  if (replaceFrom.value > store.palette.length) replaceFrom.value = store.palette.length
  if (replaceTo.value > store.palette.length) replaceTo.value = store.palette.length
}

function applyReplace(): void {
  props.replaceSlot(replaceFrom.value, replaceTo.value)
}

function paletteSnapshot(): FilamentSlot[] {
  return store.palette.map((slot) => ({ ...slot }))
}

function commitColor(color: string, previousColor: string): void {
  rememberColor(color)
  if (color.toLowerCase() === previousColor.toLowerCase()) return
  const before = paletteSnapshot()
  const active = before[store.activeSlot - 1]
  if (active) active.color = previousColor
  props.commitSlotEdit('Change filament color', before)
}

function beginLabelEdit(): void {
  labelEditBefore = paletteSnapshot()
}

function commitLabelEdit(): void {
  const before = labelEditBefore
  labelEditBefore = null
  if (before) props.commitSlotEdit('Rename filament', before)
}

// -------------------------------------------------------------- isolation flash

const LONG_PRESS_MS = 450

let pressTimer: number | null = null
let isolatedSlot: number | null = null
/** A long-press release still fires click — that click must not re-select the slot. */
let suppressClick = false

function startPress(slot: number): void {
  clearTimer()
  suppressClick = false
  pressTimer = window.setTimeout(() => {
    pressTimer = null
    isolatedSlot = slot
    suppressClick = true
    emit('isolate', slot)
  }, LONG_PRESS_MS)
}

function endPress(): void {
  clearTimer()
  if (isolatedSlot === null) return
  isolatedSlot = null
  emit('isolate', null)
}

function clearTimer(): void {
  if (pressTimer === null) return
  window.clearTimeout(pressTimer)
  pressTimer = null
}

function selectSlot(slot: number): void {
  if (suppressClick) {
    suppressClick = false
    return
  }
  store.activeSlot = slot
}
onUnmounted(endPress)
</script>

<template>
  <section class="palette-panel palette-sidebar" aria-label="Filaments">
    <div class="image-panel-head"><h2 class="palette-title">Filaments</h2></div>
    <div
      v-for="(slot, i) in store.palette"
      :key="i"
      class="slot"
      :class="{ active: store.activeSlot === i + 1 }"
      @click="store.activeSlot = i + 1"
    >
      <span class="slot-index">{{ i + 1 }}</span>
      <button
        type="button"
        class="swatch"
        :title="`Select filament ${i + 1} — hold to isolate`"
        :aria-label="`Select filament ${i + 1}: ${slot.label}`"
        :aria-pressed="store.activeSlot === i + 1"
        @click.stop="selectSlot(i + 1)"
        @pointerdown="startPress(i + 1)"
        @pointerup="endPress"
        @pointerleave="endPress"
        @pointercancel="endPress"
        @contextmenu.prevent
      ><span :style="{ background: slot.color }" /></button>
      <input v-model="slot.label" class="slot-label" :aria-label="`Name for filament ${i + 1}`" @focus="beginLabelEdit" @change="commitLabelEdit" />
    </div>
    <ColorDiscPicker
      v-model="activeColor"
      :swatches="recentColors"
      @commit="commitColor"
    />
    <div class="palette-actions">
      <button class="btn small" :disabled="store.palette.length >= MAX_SLOTS" @click="addSlot">Add filament</button>
      <button class="btn small" :disabled="store.palette.length <= 1" @click="removeSlot">Remove last filament</button>
    </div>
    <div class="palette-note">Keep these filament numbers when you assign colors in your slicer.</div>

    <details class="palette-replace">
      <summary>Replace a color across all parts</summary>
      <div class="replace-field">
        <span class="replace-chip" :style="{ background: store.palette[replaceFrom - 1]?.color }" />
        <select v-model.number="replaceFrom" class="instance-select replace-select" title="Filament to replace">
          <option v-for="(slot, i) in store.palette" :key="i" :value="i + 1">
            {{ i + 1 }} · {{ slot.label }}
          </option>
        </select>
      </div>
      <div class="replace-field">
        <span class="replace-chip" :style="{ background: store.palette[replaceTo - 1]?.color }" />
        <select v-model.number="replaceTo" class="instance-select replace-select" title="Replacement filament">
          <option v-for="(slot, i) in store.palette" :key="i" :value="i + 1">
            {{ i + 1 }} · {{ slot.label }}
          </option>
        </select>
      </div>
      <button class="btn small replace-apply" :disabled="replaceFrom === replaceTo" @click="applyReplace">
        Replace {{ replaceFrom }} with {{ replaceTo }}
      </button>
      <div class="palette-note">Repaint all areas using the first filament with the second filament. Undo restores the previous colors.</div>
    </details>
    <div v-if="store.subdividedCount > 0" class="palette-note warn">
      Fine paint details are preserved when you export. Repaint an area to replace its existing colors.
    </div>
  </section>
</template>
