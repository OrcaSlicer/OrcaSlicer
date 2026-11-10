<script setup lang="ts">
import { store } from '../store.ts'

const emit = defineEmits<{
  (e: 'select', index: number): void
}>()

function selectFromEvent(event: Event): void {
  emit('select', Number((event.target as HTMLSelectElement).value))
}
</script>

<template>
  <div v-if="store.plateLabels.length > 1" class="plate-navigator" aria-label="Plate navigation">
    <button
      class="plate-nav-btn"
      :disabled="store.activePlate === 0"
      title="Previous plate ([)"
      aria-label="Previous plate"
      @click="emit('select', store.activePlate - 1)"
    >
      ‹
    </button>
    <select
      class="plate-select"
      :value="store.activePlate"
      aria-label="Active plate"
      @change="selectFromEvent"
    >
      <option v-for="(label, index) in store.plateLabels" :key="index" :value="index">
        {{ label }}
      </option>
    </select>
    <span class="plate-count">{{ store.activePlate + 1 }} / {{ store.plateLabels.length }}</span>
    <button
      class="plate-nav-btn"
      :disabled="store.activePlate === store.plateLabels.length - 1"
      title="Next plate (])"
      aria-label="Next plate"
      @click="emit('select', store.activePlate + 1)"
    >
      ›
    </button>
  </div>
</template>
