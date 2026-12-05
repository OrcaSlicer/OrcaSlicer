<script setup lang="ts">
import { computed, ref, watch } from 'vue'
import FilamentSelect from './FilamentSelect.vue'
import { store } from '../store.ts'
import { optimizeFilamentMapping } from '../core/paint/filament-optimizer.ts'

const emit = defineEmits<{
  (e: 'close'): void
  (e: 'select', instanceIndex: number | 'all'): void
  (e: 'toggle-lock', instanceIndex: number): void
  (e: 'assign-color', instanceIndex: number, slot: number): void
  (e: 'remap-color', instanceIndex: number, from: number, to: number): void
  (e: 'remap-all', targets: Record<number, number>): void
}>()

const actionMode = ref<'remap' | 'replace'>('remap')
const assignmentSlot = ref(store.activeSlot)
const remapFrom = ref(1)
const remapTo = ref(Math.min(2, store.palette.length))
const replaceConfirm = ref(false)
const bulkTargets = ref(store.palette.map((_slot, index) => index + 1))
const optimizerTarget = ref(Math.min(4, store.palette.length))
const optimizerNotice = ref('')

const selected = computed(() => typeof store.activeInstance === 'number'
  ? store.instanceOptions.find((option) => option.index === store.activeInstance) ?? null
  : null
)
const selectedLocked = computed(() =>
  selected.value ? store.paintLockedInstances.includes(selected.value.index) : false
)
const objectCountLabel = computed(() =>
  `${store.instanceOptions.length} part${store.instanceOptions.length === 1 ? '' : 's'} on this plate`
)
const editDisabled = computed(() => selectedLocked.value || store.paintLayerLocked)
const bulkChangeCount = computed(() =>
  bulkTargets.value.reduce((count, target, index) => count + Number(target !== index + 1), 0)
)
const paintableObjectCount = computed(() =>
  store.instanceOptions.filter((option) => !store.paintLockedInstances.includes(option.index)).length
)
const bulkEditDisabled = computed(() => store.paintLayerLocked || paintableObjectCount.value === 0)

function selectObject(instanceIndex: number | 'all'): void {
  replaceConfirm.value = false
  emit('select', instanceIndex)
}

function setActionMode(mode: 'remap' | 'replace'): void {
  actionMode.value = mode
  replaceConfirm.value = false
}

function chooseAssignment(slot: number): void {
  assignmentSlot.value = slot
  replaceConfirm.value = false
}

function requestReplacement(): void {
  if (!selected.value || editDisabled.value) return
  if (!replaceConfirm.value) {
    replaceConfirm.value = true
    return
  }
  emit('assign-color', selected.value.index, assignmentSlot.value)
  replaceConfirm.value = false
}

function runRemap(): void {
  if (!selected.value || editDisabled.value || remapFrom.value === remapTo.value) return
  emit('remap-color', selected.value.index, remapFrom.value, remapTo.value)
}

function resetBulkTargets(): void {
  bulkTargets.value = store.palette.map((_slot, index) => index + 1)
  optimizerNotice.value = ''
}

function previewOptimization(): void {
  const estimate = store.toolCostEstimate
  if (!estimate) return
  const plan = optimizeFilamentMapping(
    store.palette.map((slot) => slot.color),
    estimate.slotUsage,
    optimizerTarget.value
  )
  bulkTargets.value = store.palette.map((_slot, index) => plan.mapping.get(index + 1) ?? index + 1)
  optimizerNotice.value = plan.remappedSlots > 0
    ? `${plan.usedBefore} colors → ${plan.usedAfter}. Review the replacements, then apply.`
    : `Your model already uses ${plan.usedBefore} color${plan.usedBefore === 1 ? '' : 's'}.`
}

function runBulkRemap(): void {
  if (bulkChangeCount.value === 0 || bulkEditDisabled.value) return
  const targets = Object.fromEntries(
    bulkTargets.value.map((target, index) => [index + 1, target])
  ) as Record<number, number>
  emit('remap-all', targets)
  resetBulkTargets()
}

watch(() => store.activeSlot, (slot) => { assignmentSlot.value = slot })
watch(() => store.activeInstance, () => { replaceConfirm.value = false })
watch(() => store.palette.length, (length) => {
  optimizerTarget.value = Math.min(Math.max(optimizerTarget.value, 1), length)
  assignmentSlot.value = Math.min(assignmentSlot.value, length)
  remapFrom.value = Math.min(remapFrom.value, length)
  remapTo.value = Math.min(remapTo.value, length)
  bulkTargets.value = Array.from({ length }, (_unused, index) => {
    const target = bulkTargets.value[index] ?? index + 1
    return target >= 1 && target <= length ? target : index + 1
  })
})
</script>

<template>
  <section class="palette-panel image-overlay-panel object-panel" aria-label="Parts">
    <header class="object-panel-head">
      <div>
        <div class="palette-title">Parts</div>
        <div class="palette-note">{{ objectCountLabel }}</div>
      </div>
      <button class="btn icon panel-close" title="Close" aria-label="Close parts" @click="emit('close')">
        <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round">
          <path d="m6 6 12 12M18 6 6 18" />
        </svg>
      </button>
    </header>

    <div class="object-section-label">
      <span>Paint scope</span>
      <button
        v-if="store.activeInstance !== 'all'"
        class="object-global-colors"
        type="button"
        @click="selectObject('all')"
      >Replace colors across parts</button>
      <small v-else>Every unlocked part</small>
    </div>

    <div class="object-list" role="listbox" aria-label="Parts on current plate">
      <button
        class="object-row object-all"
        :class="{ active: store.activeInstance === 'all' }"
        role="option"
        :aria-selected="store.activeInstance === 'all'"
        @click="selectObject('all')"
      >
        <span class="object-cube all" aria-hidden="true">
          <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linejoin="round">
            <path d="m9 4 6 3.3v6.5L9 17l-6-3.2V7.3L9 4Z" />
            <path d="m15 8 6 3.2v6.5L15 21l-4-2.2" />
          </svg>
        </span>
        <span class="object-row-copy"><strong>All parts</strong><small>Paint every unlocked part</small></span>
        <span class="object-count">{{ store.instanceOptions.length }}</span>
      </button>

      <div
        v-for="option in store.instanceOptions"
        :key="option.index"
        class="object-row"
        :class="{ active: store.activeInstance === option.index, locked: store.paintLockedInstances.includes(option.index) }"
        role="option"
        :aria-selected="store.activeInstance === option.index"
        tabindex="0"
        @click="selectObject(option.index)"
        @keydown.enter.prevent="selectObject(option.index)"
        @keydown.space.prevent="selectObject(option.index)"
      >
        <span class="object-cube" aria-hidden="true">
          <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linejoin="round">
            <path d="m12 3 8 4.5v9L12 21l-8-4.5v-9L12 3Z" />
            <path d="m4 7.5 8 4.5 8-4.5M12 12v9" />
          </svg>
        </span>
        <span class="object-row-copy">
          <strong :title="option.label">{{ option.label }}</strong>
          <small>{{ store.paintLockedInstances.includes(option.index) ? 'Paint protected' : 'Paintable' }}</small>
        </span>
        <button
          class="object-lock"
          :class="{ active: store.paintLockedInstances.includes(option.index) }"
          :title="store.paintLockedInstances.includes(option.index) ? 'Allow painting' : 'Protect from painting'"
          :aria-label="store.paintLockedInstances.includes(option.index) ? `Unlock ${option.label}` : `Lock ${option.label}`"
          @click.stop="emit('toggle-lock', option.index)"
        >
          <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8">
            <rect x="5" y="10" width="14" height="10" rx="2" />
            <path :d="store.paintLockedInstances.includes(option.index) ? 'M8 10V7a4 4 0 0 1 8 0v3' : 'M16 10V7a4 4 0 0 0-8 0'" />
          </svg>
        </button>
      </div>
    </div>

    <template v-if="store.activeInstance === 'all'">
      <div class="object-inspector-heading">
        <div>
          <span>Selected</span>
          <strong>All parts</strong>
        </div>
        <span class="object-count">{{ paintableObjectCount }} paintable</span>
      </div>

      <div class="object-bulk-head">
        <div class="object-action-intro">
          <strong>Replace colors across parts</strong>
          <p>Choose a replacement for each filament color, then apply your changes.</p>
        </div>
        <button class="object-reset-map" :disabled="bulkChangeCount === 0" @click="resetBulkTargets">Reset</button>
      </div>

      <fieldset class="object-action-content" :disabled="bulkEditDisabled">
        <div class="object-optimizer">
          <div>
            <strong>Filament optimizer</strong>
            <small>Merge least-used colors into closest existing filaments.</small>
          </div>
          <label>
            <span>Max</span>
            <select v-model.number="optimizerTarget" aria-label="Maximum filament colors">
              <option v-for="count in store.palette.length" :key="count" :value="count">{{ count }}</option>
            </select>
          </label>
          <button class="btn small" :disabled="!store.toolCostEstimate" @click="previewOptimization">Preview</button>
        </div>
        <p v-if="optimizerNotice" class="object-optimizer-notice">{{ optimizerNotice }}</p>
        <div class="object-map-list">
          <div v-for="(slot, index) in store.palette" :key="index" class="object-map-row">
            <div class="object-map-source">
              <i :style="{ background: slot.color }" />
              <span><strong>Filament {{ index + 1 }}</strong><small>{{ slot.label }}</small></span>
            </div>
            <span class="object-map-arrow" aria-hidden="true">→</span>
            <FilamentSelect v-model="bulkTargets[index]" :ariaLabel="`Replacement for filament ${index + 1}`" />
          </div>
        </div>
        <p class="object-bulk-note">
          Applies to {{ paintableObjectCount }} unlocked part{{ paintableObjectCount === 1 ? '' : 's' }} on this plate. Protected parts keep their colors.
        </p>
        <button
          class="btn primary object-apply"
          :disabled="bulkChangeCount === 0 || bulkEditDisabled"
          @click="runBulkRemap"
        >{{ bulkChangeCount ? `Replace ${bulkChangeCount} color${bulkChangeCount === 1 ? '' : 's'}` : 'Replace colors' }}</button>
      </fieldset>
    </template>

    <template v-else-if="selected">
      <div class="object-inspector-heading">
        <div>
          <span>Selected</span>
          <strong>{{ selected.label }}</strong>
        </div>
        <span v-if="selectedLocked" class="object-protected-pill">Protected</span>
      </div>

      <div v-if="selectedLocked" class="object-lock-note">
        <span>Painting and color edits blocked.</span>
        <button class="btn small" @click="emit('toggle-lock', selected.index)">Allow painting</button>
      </div>

      <nav class="object-action-tabs" aria-label="Part color action">
        <button :class="{ active: actionMode === 'remap' }" @click="setActionMode('remap')">Remap</button>
        <button :class="{ active: actionMode === 'replace' }" @click="setActionMode('replace')">Whole part</button>
      </nav>

      <fieldset class="object-action-content" :disabled="editDisabled">
        <template v-if="actionMode === 'remap'">
          <div class="object-action-intro">
            <strong>Swap one filament on this part</strong>
            <p>Painted shapes stay intact. Other painted colors stay as they are.</p>
          </div>

          <div class="object-remap-row">
            <label>
              <span>From</span>
              <FilamentSelect v-model="remapFrom" ariaLabel="Remap from filament" />
            </label>
            <span class="object-remap-arrow" aria-hidden="true">→</span>
            <label>
              <span>To</span>
              <FilamentSelect v-model="remapTo" ariaLabel="Remap to filament" />
            </label>
          </div>

          <button
            class="btn primary object-apply"
            :disabled="remapFrom === remapTo"
            @click="runRemap"
          >Remap on {{ selected.label }}</button>
        </template>

        <template v-else>
          <div class="object-action-intro danger">
            <strong>Make part one color</strong>
            <p>Replaces every painted region on {{ selected.label }}.</p>
          </div>

          <div class="object-filament-grid" aria-label="Replacement filament">
            <button
              v-for="(slot, index) in store.palette"
              :key="index"
              type="button"
              :class="{ active: assignmentSlot === index + 1 }"
              :title="`Filament ${index + 1} · ${slot.label}`"
              :aria-label="`Choose filament ${index + 1}`"
              @click="chooseAssignment(index + 1)"
            >
              <span :style="{ background: slot.color }" />
              <b>{{ index + 1 }}</b>
            </button>
          </div>

          <div class="object-choice-summary">
            <span :style="{ background: store.palette[assignmentSlot - 1]?.color }" />
            <div><strong>Filament {{ assignmentSlot }}</strong><small>{{ store.palette[assignmentSlot - 1]?.label }}</small></div>
          </div>

          <div v-if="replaceConfirm" class="object-replace-confirm" role="alert">
            <div><strong>Recolor whole part?</strong><small>Undo restores previous colors.</small></div>
            <button class="btn small" @click="replaceConfirm = false">Cancel</button>
            <button class="btn small danger-confirm" @click="requestReplacement">Recolor</button>
          </div>
          <button v-else class="btn object-apply replace-action" @click="requestReplacement">
            Set part to filament {{ assignmentSlot }}
          </button>
        </template>
      </fieldset>
    </template>
  </section>
</template>
