<script setup lang="ts">
import type { RealityReport } from '../core/print/reality.ts'
import { store } from '../store.ts'

defineProps<{ report: RealityReport | null }>()
defineEmits<{ (e: 'analyze'): void; (e: 'make-printable'): void; (e: 'close'): void }>()

const modes = [
  ['original', 'Source'], ['current', 'Current'], ['slicer', 'Slicer'], ['physical', 'Physical'],
] as const
</script>

<template>
  <section class="palette-panel print-reality-panel" aria-label="Print preflight">
    <div class="image-panel-head">
      <div>
        <div class="palette-title">Print Preflight</div>
        <div class="palette-note">0.4mm nozzle · 0.2mm layer estimate</div>
      </div>
      <button class="btn icon panel-close" @click="$emit('close')">×</button>
    </div>

    <div class="reality-modes">
      <button
        v-for="mode in modes" :key="mode[0]" class="reality-mode"
        :class="{ active: store.printRealityMode === mode[0] }"
        @click="store.printRealityMode = mode[0]"
      >
        <span class="reality-chip" :class="mode[0]" />
        {{ mode[1] }}
      </button>
    </div>

    <button class="btn assembly-action primary" @click="$emit('analyze')">Analyze painted 3MF</button>

    <template v-if="report">
      <div class="reality-score" :class="{ warn: report.score < 80 }">
        <strong>{{ report.score }}</strong><span>/100 estimated print score</span>
      </div>
      <div class="reality-metrics">
        <span><b>{{ report.estimatedSwaps }}</b> swaps</span>
        <span><b>{{ report.estimatedPurgeGrams }}g</b> purge</span>
        <span><b>+{{ report.estimatedAddedMinutes }}m</b> time</span>
      </div>
      <div v-if="report.issues.length" class="reality-issues">
        <div v-for="(issue, index) in report.issues.slice(0, 12)" :key="index" class="reality-issue" :class="issue.severity">
          <span>{{ issue.severity === 'error' ? '!' : '△' }}</span>{{ issue.message }}
        </div>
        <div v-if="report.issues.length > 12" class="palette-note">+{{ report.issues.length - 12 }} more issues</div>
      </div>
      <div v-else class="palette-note">No print-risk patterns found.</div>
      <button class="btn assembly-action primary" :disabled="report.issues.length === 0" @click="$emit('make-printable')">
        Make Printable
      </button>
      <div class="palette-note">Convert your visible artwork to printable colors and clean up fragile patches. Undo restores your artwork.</div>
    </template>
  </section>
</template>
