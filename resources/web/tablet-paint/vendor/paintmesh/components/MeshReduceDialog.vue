<script setup lang="ts">
import { computed, nextTick, onMounted, ref } from 'vue'

export interface MeshReducePart {
  meshIndex: number
  label: string
  triangles: number
  instanceCount: number
  painted: boolean
}

const props = defineProps<{
  parts: MeshReducePart[]
  initialMeshIndex: number
}>()

const emit = defineEmits<{
  (e: 'apply', request: { meshIndex: number; targetRatio: number; toleranceMm: number }): void
  (e: 'close'): void
}>()

const selectedMeshIndex = ref(props.initialMeshIndex)
const keepPercent = ref(25)
const toleranceMm = ref(0.05)
const applyButton = ref<HTMLButtonElement | null>(null)
const selected = computed(() => props.parts.find((part) => part.meshIndex === selectedMeshIndex.value) ?? props.parts[0])
const targetTriangles = computed(() => Math.max(4, Math.floor((selected.value?.triangles ?? 0) * keepPercent.value / 100)))

function apply(): void {
  if (!selected.value) return
  emit('apply', {
    meshIndex: selected.value.meshIndex,
    targetRatio: keepPercent.value / 100,
    toleranceMm: toleranceMm.value,
  })
}

onMounted(() => {
  void nextTick(() => applyButton.value?.focus())
})
</script>

<template>
  <div class="scene-import-backdrop" @mousedown.self="$emit('close')">
    <section class="scene-import-dialog mesh-reduce-dialog" v-modal="() => $emit('close')" role="dialog" aria-modal="true" aria-labelledby="mesh-reduce-title">
      <div class="scene-import-icon mesh-reduce-icon" aria-hidden="true"><strata-icon name="minimize-2"></strata-icon></div>
      <h2 id="mesh-reduce-title">Simplify model</h2>
      <p class="scene-import-lead">Simplify dense geometry while preserving shape and open boundaries.</p>

      <label class="mesh-reduce-field">
        <span>Part</span>
        <select v-model.number="selectedMeshIndex">
          <option v-for="part in parts" :key="part.meshIndex" :value="part.meshIndex">
            {{ part.label }} · {{ part.triangles.toLocaleString() }} triangles
          </option>
        </select>
      </label>

      <div v-if="selected" class="mesh-reduce-stats">
        <div><span>Current</span><strong>{{ selected.triangles.toLocaleString() }}</strong></div>
        <div><span>Requested</span><strong>≈ {{ targetTriangles.toLocaleString() }}</strong></div>
        <div v-if="selected.instanceCount > 1"><span>Shared copies</span><strong>{{ selected.instanceCount }}</strong></div>
      </div>

      <label class="mesh-reduce-field">
        <span>Keep {{ keepPercent }}%</span>
        <input v-model.number="keepPercent" type="range" min="10" max="80" step="5" />
      </label>

      <label class="mesh-reduce-field">
        <span>Shape tolerance</span>
        <select v-model.number="toleranceMm">
          <option :value="0.03">Fine · 0.03mm</option>
          <option :value="0.05">Print-safe · 0.05mm</option>
          <option :value="0.1">Aggressive · 0.10mm</option>
          <option :value="0.2">Maximum · 0.20mm</option>
        </select>
      </label>

      <p v-if="selected?.painted" class="mesh-reduce-warning">
        Simplifying clears the paint on this part; other parts keep their paint.
      </p>
      <p class="mesh-reduce-note">
        The result may keep more detail to preserve your model’s shape. Simplifying clears your undo history; save a project first.
      </p>

      <div class="mesh-reduce-actions">
        <button class="btn" @click="$emit('close')">Cancel</button>
        <button ref="applyButton" class="btn primary" :disabled="!selected || selected.triangles < 8" @click="apply">
          {{ selected?.painted ? 'Simplify and clear paint' : 'Simplify model' }}
        </button>
      </div>
    </section>
  </div>
</template>
