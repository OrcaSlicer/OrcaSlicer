<script setup lang="ts">
import { store, type LayoutView } from '../store.ts'

defineEmits<{ (e: 'layout', view: LayoutView): void }>()
</script>

<template>
  <nav v-if="store.fileName" class="workspace-switcher" aria-label="Model workspace">
    <button
      :class="{ active: store.layoutView === 'print' }"
      title="Separated print-plate layout"
      @click="$emit('layout', 'print')"
    >
      <svg viewBox="0 0 20 20" fill="none" stroke="currentColor" stroke-width="1.5">
        <path d="M3 15.5h14M5 12h4V8H5v4Zm6 0h4V5h-4v7Z" />
      </svg>
      Print
    </button>
    <button
      :class="{ active: store.layoutView === 'assembly' }"
      title="Arrange parts to position artwork across them (Y)"
      @click="$emit('layout', 'assembly')"
    >
      <svg viewBox="0 0 20 20" fill="none" stroke="currentColor" stroke-width="1.5">
        <path d="m4 6 4-2 4 2-4 2-4-2Zm4 2v5M12 9l4 2-4 2-4-2" />
      </svg>
      Arrange
    </button>
  </nav>
</template>
