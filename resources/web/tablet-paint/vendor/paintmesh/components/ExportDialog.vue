<script setup lang="ts">
import { computed, nextTick, onMounted, ref } from 'vue'
import {
  customPrinterExportProfile,
  PRINTER_EXPORT_PROFILES,
  printerExportProfile,
  type PrinterExportProfile,
} from '../core/printer-profiles.ts'
import type { RealityReport } from '../core/print/reality.ts'
import { store } from '../store.ts'

defineProps<{ report: RealityReport | null }>()

const emit = defineEmits<{
  (e: 'export', profile: PrinterExportProfile | null): void
  (e: 'close'): void
  (e: 'analyze'): void
  (e: 'make-printable'): void
  (e: 'preview-preflight'): void
}>()

const printerSearch = ref<HTMLInputElement | null>(null)
const printerQuery = ref('')
const filteredProfiles = computed(() => {
  const query = printerQuery.value.trim().toLocaleLowerCase()
  if (!query) return PRINTER_EXPORT_PROFILES
  return PRINTER_EXPORT_PROFILES.filter((profile) =>
    profile.id === store.exportPrinterProfileId ||
    `${profile.vendor} ${profile.model} ${profile.name}`.toLocaleLowerCase().includes(query)
  )
})
const vendors = computed(() => [...new Set(filteredProfiles.value.map((profile) => profile.vendor))])
const selected = computed(() => printerExportProfile(store.exportPrinterProfileId))
const custom = computed(() => store.exportPrinterProfileId === 'custom')

function printerDisplayName(profile: PrinterExportProfile): string {
  const prefix = `${profile.vendor} `
  return profile.model.startsWith(prefix) ? profile.model.slice(prefix.length) : profile.model
}

function submit(): void {
  const profile = custom.value
    ? customPrinterExportProfile(store.exportCustomPrinter)
    : selected.value
  emit('export', profile)
}

onMounted(() => {
  void nextTick(() => printerSearch.value?.focus())
})
</script>

<template>
  <div class="scene-import-backdrop" @mousedown.self="$emit('close')">
    <form
      class="scene-import-dialog export-dialog" v-modal="() => $emit('close')"
      role="dialog"
      aria-modal="true"
      aria-labelledby="export-title"
      @submit.prevent="submit"
    >
      <h2 id="export-title">Export painted 3MF</h2>
      <p class="scene-import-lead">Choose the printer you’ll use to slice your model.</p>

      <label class="mesh-reduce-field export-printer-search">
        <span>Search printers</span>
        <input ref="printerSearch" v-model="printerQuery" type="search" aria-label="Search printers" placeholder="Brand or model" autocomplete="off" />
        <small v-if="printerQuery.trim()">{{ filteredProfiles.length }} printer{{ filteredProfiles.length === 1 ? '' : 's' }} found</small>
      </label>

      <label class="mesh-reduce-field">
        <span>Printer profile</span>
        <select v-model="store.exportPrinterProfileId" @change="printerQuery = ''">
          <option value="keep-source">Keep imported printer</option>
          <optgroup v-for="vendor in vendors" :key="vendor" :label="vendor">
            <option
              v-for="profile in filteredProfiles.filter((candidate) => candidate.vendor === vendor)"
              :key="profile.id"
              :value="profile.id"
            >
              {{ printerDisplayName(profile) }}
            </option>
          </optgroup>
          <option value="custom">Custom Orca profile…</option>
        </select>
      </label>

      <div v-if="selected" class="export-profile-summary">
        <span>{{ selected.vendor }}</span>
        <strong>Standard 0.4mm</strong>
        <small v-if="selected.printableArea && selected.printableHeight">
          {{ selected.printableArea[1]?.split('x')[0] }} ×
          {{ selected.printableArea[2]?.split('x')[1] }} ×
          {{ selected.printableHeight }}mm
        </small>
      </div>

      <div v-else-if="store.exportPrinterProfileId === 'keep-source'" class="export-profile-summary keep-source">
        <strong>Keep the printer from your model</strong>
        <small>Your painted colors will be included. For an STL, choose your printer in the slicer.</small>
      </div>

      <fieldset v-if="custom" class="export-custom-fields">
        <legend>Custom Orca preset</legend>
        <label>
          <span>Exact preset name</span>
          <input v-model.trim="store.exportCustomPrinter.name" placeholder="My Printer 0.4 nozzle" required />
        </label>
        <label>
          <span>Printer model</span>
          <input v-model.trim="store.exportCustomPrinter.model" placeholder="My Printer" required />
        </label>
        <div class="export-custom-grid">
          <label>
            <span>Bed X</span>
            <input v-model.number="store.exportCustomPrinter.width" type="number" min="20" max="2000" step="1" required />
          </label>
          <label>
            <span>Bed Y</span>
            <input v-model.number="store.exportCustomPrinter.depth" type="number" min="20" max="2000" step="1" required />
          </label>
          <label>
            <span>Height</span>
            <input v-model.number="store.exportCustomPrinter.height" type="number" min="20" max="2000" step="1" required />
          </label>
        </div>
      </fieldset>

      <p class="mesh-reduce-note export-note">
        These presets use a 0.4 mm nozzle and Generic PLA. Check your filament assignments in the slicer before printing.
      </p>

      <fieldset class="export-custom-fields paint-depth-fields">
        <legend>Paint depth</legend>
        <label>
          <span>Colored region</span>
          <select v-model="store.paintDepthMode">
            <option value="through">Entire model · recommended</option>
            <option value="surface">Surface only · may reveal filament 1</option>
            <option value="walls">Wall count</option>
            <option value="millimeters">Exact depth</option>
          </select>
        </label>
        <label v-if="store.paintDepthMode === 'walls'">
          <span>Walls · 0.4mm each</span>
          <input v-model.number="store.paintDepthWalls" type="number" min="1" max="20" step="1" />
        </label>
        <label v-if="store.paintDepthMode === 'millimeters'">
          <span>Depth · mm</span>
          <input v-model.number="store.paintDepthMm" type="number" min="0.1" max="100" step="0.1" />
        </label>
        <small>Entire model keeps painted boundaries solid. Limited depth can expose filament 1 near narrow edges.</small>
      </fieldset>

      <section class="export-preflight" aria-label="Print preflight">
        <div class="export-preflight-head">
          <div>
            <strong>Print preflight</strong>
            <small>Estimate fragile paint, swaps, purge, and added time.</small>
          </div>
          <button type="button" class="btn small" @click="$emit('analyze')">
            {{ report ? 'Analyze again' : 'Analyze' }}
          </button>
        </div>
        <template v-if="report">
          <div class="export-preflight-score" :class="{ warn: report.score < 80 }">
            <strong>{{ report.score }}</strong>
            <span>/100 estimated print score</span>
          </div>
          <div class="export-preflight-metrics">
            <span><b>{{ report.estimatedSwaps }}</b> swaps</span>
            <span><b>{{ report.estimatedPurgeGrams }}g</b> purge</span>
            <span><b>+{{ report.estimatedAddedMinutes }}m</b> time</span>
          </div>
          <div class="export-preflight-actions">
            <button type="button" class="btn small" @click="$emit('preview-preflight')">Preview on model</button>
            <button
              type="button"
              class="btn small"
              :disabled="report.issues.length === 0"
              @click="$emit('make-printable')"
            >Fix {{ report.issues.length }} issue{{ report.issues.length === 1 ? '' : 's' }}</button>
          </div>
        </template>
        <p v-else>Optional. Export works without analysis.</p>
      </section>

      <div class="mesh-reduce-actions">
        <button type="button" class="btn" @click="$emit('close')">Cancel</button>
        <button type="submit" class="btn primary">Export 3MF</button>
      </div>
    </form>
  </div>
</template>
