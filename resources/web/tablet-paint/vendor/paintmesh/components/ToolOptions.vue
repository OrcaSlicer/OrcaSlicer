<script setup lang="ts">
import { computed, ref, watch } from 'vue'
import { store, type StrokeLock, type SymmetryAxis } from '../store.ts'

defineEmits<{ (e: 'gap-fill'): void }>()
const props = defineProps<{ compact?: boolean }>()
const expanded = ref(false)
watch(() => store.tool, () => { expanded.value = false })
watch(() => props.compact, () => { expanded.value = false })

const AXES: Exclude<SymmetryAxis, 'off'>[] = ['x', 'y', 'z']
const toolName = computed(() => ({
  brush: 'Brush',
  sphere: 'Sphere',
  triangle: 'Triangle',
  height: 'Height range',
  fill: 'Fill',
  region: 'Smart region',
  gap: 'Gap fill',
  eraser: 'Eraser',
  lasso: 'Lasso',
  picker: 'Eyedropper',
}[store.tool]))

function toggleStrokeLock(lock: Exclude<StrokeLock, 'off'>): void {
  store.strokeLock = store.strokeLock === lock ? 'off' : lock
}

function eventNumber(event: Event): number | null {
  const value = Number((event.target as HTMLInputElement).value)
  return Number.isFinite(value) ? value : null
}

function setHeightRange(event: Event): void {
  const value = eventNumber(event)
  if (value === null) return
  store.heightRangeMm = Math.min(Math.max(value, 0.1), 500)
  if (store.heightBandStartMm !== null) store.heightBandEndMm = store.heightBandStartMm + store.heightRangeMm
}

function setHeightStart(event: Event): void {
  const value = eventNumber(event)
  if (value === null) return
  const previousEnd = store.heightBandEndMm
  store.heightBandStartMm = value
  store.heightBandEndMm = previousEnd !== null && previousEnd > value ? previousEnd : value + store.heightRangeMm
  store.heightRangeMm = store.heightBandEndMm - value
  store.heightBandPinned = true
}

function setHeightEnd(event: Event): void {
  const value = eventNumber(event)
  const start = store.heightBandStartMm
  if (value === null || start === null) return
  store.heightBandEndMm = Math.max(value, start + 0.1)
  store.heightRangeMm = store.heightBandEndMm - start
  store.heightBandPinned = true
}

function lockHeightBand(): void {
  if (store.heightBandStartMm === null || store.heightBandEndMm === null) return
  store.heightBandPinned = true
}
</script>

<template>
  <aside v-if="store.fileName && store.mode === 'paint'" class="tool-options" :aria-label="`${toolName} options`">
    <button v-if="compact" class="btn tool-options-toggle" :aria-expanded="expanded" aria-controls="paint-tool-settings"
      @click="expanded = !expanded">{{ expanded ? 'Hide' : 'Show' }} {{ toolName.toLowerCase() }} options</button>
    <div v-show="!compact || expanded" id="paint-tool-settings">
    <div class="tool-options-head">
      <strong>{{ toolName }}</strong>
      <span v-if="store.tool === 'triangle'">Paint one triangle</span>
      <span v-else-if="store.tool === 'region'">Crease-bounded selection</span>
      <span v-else-if="store.tool === 'lasso'">Draw closed selection</span>
      <span v-else-if="store.tool === 'picker'">Sample model color</span>
    </div>

    <label v-if="store.tool === 'brush' || store.tool === 'eraser'" class="tool-option-slider">
      <span>Size <b>{{ store.brushRadiusPx }}px</b></span>
      <input v-model.number="store.brushRadiusPx" type="range" min="6" max="90" step="1" />
    </label>

    <label v-else-if="store.tool === 'sphere'" class="tool-option-slider">
      <span>Radius <b>{{ store.sphereRadiusMm.toFixed(1) }}mm</b></span>
      <input v-model.number="store.sphereRadiusMm" type="range" min="0.5" max="25" step="0.5" />
    </label>

    <div v-else-if="store.tool === 'height'" class="height-options">
      <label class="tool-option-slider">
        <span>Band <b>{{ store.heightRangeMm.toFixed(1) }}mm</b></span>
        <input :value="store.heightRangeMm" type="range" min="0.1" max="50" step="0.1" @input="setHeightRange" />
      </label>
      <div class="height-bounds-grid">
        <label class="height-bound start">
          <span><i class="height-bound-dot" />Start</span>
          <input class="height-number" :value="store.heightBandStartMm?.toFixed(1) ?? ''" type="number" step="0.1" placeholder="—" @change="setHeightStart" />
        </label>
        <label class="height-bound end">
          <span><i class="height-bound-dot" />End</span>
          <input class="height-number" :value="store.heightBandEndMm?.toFixed(1) ?? ''" type="number" step="0.1" placeholder="—" @change="setHeightEnd" />
        </label>
      </div>
      <button
        v-if="store.heightBandPinned"
        class="option-chip active"
        @click="store.heightBandPinned = false"
      >Follow surface</button>
      <button v-else class="option-chip" :disabled="store.heightBandStartMm === null" @click="lockHeightBand">Lock range</button>
    </div>

    <div v-else-if="store.tool === 'fill'" class="tool-options-stack">
      <div class="option-segmented">
        <button :class="{ active: store.fillMode === 'segment' }" @click="store.fillMode = 'segment'">Segment</button>
        <button :class="{ active: store.fillMode === 'angle' }" @click="store.fillMode = 'angle'">Angle</button>
      </div>
      <label v-if="store.fillMode === 'segment'" class="tool-option-slider">
        <span>Edge stop <b>{{ store.segmentAngleDeg }}°</b></span>
        <input v-model.number="store.segmentAngleDeg" type="range" min="20" max="70" step="1" />
      </label>
      <label v-else class="tool-option-slider">
        <span>Fill angle <b>{{ store.fillAngleDeg }}°</b></span>
        <input v-model.number="store.fillAngleDeg" type="range" min="5" max="90" step="1" />
      </label>
    </div>

    <div v-else-if="store.tool === 'region'" class="tool-options-stack">
      <label class="tool-option-slider">
        <span>Edge threshold <b>{{ store.regionAngleDeg }}°</b></span>
        <input v-model.number="store.regionAngleDeg" type="range" min="5" max="90" step="1" />
        <small>Lower values stop at softer creases</small>
      </label>
    </div>

    <div v-else-if="store.tool === 'gap'" class="tool-options-stack">
      <label class="tool-option-slider">
        <span>Max area <b>{{ store.gapAreaMm2.toFixed(1) }}mm²</b></span>
        <input v-model.number="store.gapAreaMm2" type="range" min="0.2" max="5" step="0.2" />
      </label>
      <button class="option-apply" @click="$emit('gap-fill')">Fill small gaps</button>
    </div>

    <div v-if="store.tool === 'brush' || store.tool === 'eraser'" class="inside-lines-control">
      <button
        type="button"
        class="inside-lines-toggle"
        :class="{ active: store.colorInsideLines }"
        :aria-pressed="store.colorInsideLines"
        @click="store.colorInsideLines = !store.colorInsideLines"
      >
        <span>
          <strong>Color inside lines</strong>
          <small>Keep each stroke on its first surface</small>
        </span>
        <i aria-hidden="true" />
      </button>
      <div v-if="store.colorInsideLines" class="option-segmented inside-lines-mode">
        <button
          :class="{ active: store.colorInsideLinesMode === 'angle' }"
          @click="store.colorInsideLinesMode = 'angle'"
        >Angle</button>
        <button
          :class="{ active: store.colorInsideLinesMode === 'depth' }"
          @click="store.colorInsideLinesMode = 'depth'"
        >Surface depth</button>
      </div>
      <label
        v-if="store.colorInsideLines && store.colorInsideLinesMode === 'angle'"
        class="tool-option-slider inside-lines-threshold"
      >
        <span>Angle threshold <b>{{ store.colorInsideLinesThresholdDeg }}°</b></span>
        <input
          v-model.number="store.colorInsideLinesThresholdDeg"
          type="range"
          min="5"
          max="90"
          step="1"
          aria-label="Color inside lines edge threshold"
        />
        <small>Lower stops at softer creases</small>
      </label>
      <label
        v-else-if="store.colorInsideLines"
        class="tool-option-slider inside-lines-threshold"
      >
        <span>Depth limit <b>{{ store.colorInsideLinesDepthMm.toFixed(1) }}mm</b></span>
        <input
          v-model.number="store.colorInsideLinesDepthMm"
          type="range"
          min="0.1"
          max="10"
          step="0.1"
          aria-label="Color inside lines surface depth limit"
        />
        <small>Distance from first-touched surface</small>
      </label>
    </div>

    <div v-if="['brush', 'sphere', 'triangle', 'eraser'].includes(store.tool)" class="tool-option-group">
      <span class="tool-option-group-label">Stroke assist</span>
      <div class="tool-options-row">
        <button class="option-chip" :class="{ active: store.strokeLock === 'vertical' }" @click="toggleStrokeLock('vertical')">Vertical</button>
        <button class="option-chip" :class="{ active: store.strokeLock === 'horizontal' }" @click="toggleStrokeLock('horizontal')">Horizontal</button>
        <button
          v-if="store.tool === 'brush' || store.tool === 'eraser'"
          class="option-chip"
          :class="{ active: store.pressureSize }"
          @click="store.pressureSize = !store.pressureSize"
        >Pressure</button>
      </div>
    </div>

    <div v-if="!['gap', 'picker'].includes(store.tool)" class="tool-option-group option-row-secondary">
      <span class="tool-option-group-label">Symmetry</span>
      <div class="tool-options-row">
        <button class="option-chip" :class="{ active: store.symmetry !== 'off' }" @click="store.symmetry = store.symmetry === 'off' ? 'x' : 'off'">Mirror</button>
        <template v-if="store.symmetry !== 'off'">
          <button v-for="axis in AXES" :key="axis" class="option-chip axis-chip" :class="{ active: store.symmetry === axis }" @click="store.symmetry = axis">{{ axis.toUpperCase() }}</button>
        </template>
      </div>
    </div>

    <label v-if="store.instanceOptions.length > 1" class="tool-instance-field">
      <span>Paint object</span>
      <select v-model="store.activeInstance" class="tool-instance-select">
        <option value="all">All objects</option>
        <option v-for="option in store.instanceOptions" :key="option.index" :value="option.index">{{ option.label }}</option>
      </select>
    </label>
    <div class="tool-options-camera-hint">Empty-space or right-drag orbits · Space-drag pans.</div>
    </div>
  </aside>
</template>
