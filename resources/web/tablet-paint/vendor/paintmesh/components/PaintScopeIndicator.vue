<script setup lang="ts">
import { computed } from 'vue'
import { store } from '../store.ts'

const selected = computed(() => typeof store.activeInstance === 'number'
  ? store.instanceOptions.find((option) => option.index === store.activeInstance) ?? null
  : null
)

const visible = computed(() => Boolean(
  store.fileName && selected.value && store.mode !== 'assemble'
))

const protectedFromPaint = computed(() => selected.value
  ? store.paintLockedInstances.includes(selected.value.index)
  : false
)

function clearScope(): void {
  store.activeInstance = 'all'
}
</script>

<template>
  <aside v-if="visible" class="paint-scope-indicator" aria-label="Active paint scope" aria-live="polite">
    <span class="paint-scope-icon" aria-hidden="true">
      <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.7" stroke-linejoin="round">
        <path d="m12 3 8 4.5v9L12 21l-8-4.5v-9L12 3Z" />
        <path d="m4 7.5 8 4.5 8-4.5M12 12v9" />
      </svg>
    </span>
    <span class="paint-scope-copy">
      <strong>{{ store.mode === 'paint' ? 'Painting' : 'Selected' }} {{ selected?.label }}</strong>
      <small>{{ protectedFromPaint ? 'Protected from painting' : 'Only this part will be painted' }}</small>
    </span>
    <button type="button" @click="clearScope">All parts</button>
  </aside>
</template>
