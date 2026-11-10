<script setup lang="ts">
import { ref } from 'vue'
import { store } from '../store.ts'

const emit = defineEmits<{
  (e: 'preview', kind: 'crevice' | 'edge', threshold: number): void
  (e: 'apply', kind: 'crevice' | 'edge', threshold: number): void
  (e: 'close'): void
}>()

const creviceCoverage = ref(15)
const edgeAngle = ref(35)
</script>

<template>
  <div class="palette-backdrop" @click="emit('close')" />
  <div class="palette-panel smart-panel">
    <div class="palette-title">Surface Effects</div>

    <div class="smart-row">
      <div class="smart-row-head">
        <span>Crevice shading</span>
        <button class="btn small" @click="emit('apply', 'crevice', creviceCoverage / 100)">Apply</button>
      </div>
      <label class="slider smart-slider">
        <input
          v-model.number="creviceCoverage"
          type="range"
          min="2"
          max="50"
          step="1"
          @input="emit('preview', 'crevice', creviceCoverage / 100)"
        />
        <span>{{ creviceCoverage }}%</span>
      </label>
      <div class="palette-note">Shades the most recessed part of the surface — slider sets how much.</div>
    </div>

    <div class="smart-row">
      <div class="smart-row-head">
        <span>Sharp edges</span>
        <button class="btn small" @click="emit('apply', 'edge', edgeAngle)">Apply</button>
      </div>
      <label class="slider smart-slider">
        <input
          v-model.number="edgeAngle"
          type="range"
          min="15"
          max="80"
          step="1"
          @input="emit('preview', 'edge', edgeAngle)"
        />
        <span>{{ edgeAngle }}°</span>
      </label>
      <div class="palette-note">Finds creases sharper than this angle — toon-outline look.</div>
    </div>

    <div class="palette-note">
      Preview and Apply use the active filament
      <span
        class="smart-color-chip"
        :style="{ background: store.palette[store.activeSlot - 1]?.color }"
      />
      — choose a filament first. Undo restores the previous paint.
    </div>
  </div>
</template>
