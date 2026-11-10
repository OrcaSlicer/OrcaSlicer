<script setup lang="ts">
import { store } from '../store.ts'

withDefaults(defineProps<{
  showUtilities?: boolean
}>(), {
  showUtilities: true,
})

defineEmits<{
  (e: 'undo'): void
  (e: 'redo'): void
  (e: 'fit'): void
}>()

function selectTransform(mode: 'translate' | 'rotate'): void {
  store.mode = 'assemble'
  store.assemblyPlaceOnFace = false
  store.assemblyPhysics = false
  store.assemblyTransformMode = mode
}

function togglePlaceOnFace(): void {
  const active = store.mode !== 'assemble' || !store.assemblyPlaceOnFace
  store.mode = 'assemble'
  store.assemblyPhysics = false
  store.assemblyPlaceOnFace = active
}

function togglePhysics(): void {
  const active = store.mode !== 'assemble' || !store.assemblyPhysics
  store.mode = 'assemble'
  store.assemblyPlaceOnFace = false
  store.assemblyPhysics = active
}
</script>

<template>
  <div class="tool-rail assembly-tool-rail" aria-label="Assembly tools">
    <span class="rail-group-label">Arrange</span>
    <button
      class="tool-btn"
      :class="{ active: store.mode === 'assemble' && store.assemblyTransformMode === 'translate' && !store.assemblyPlaceOnFace && !store.assemblyPhysics }"
      title="Arrange: move part (M)"
      aria-label="Move part"
      aria-keyshortcuts="M"
      @click="selectTransform('translate')"
    >
      <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">
        <path d="M12 2v20M2 12h20M12 2 9 5m3-3 3 3M12 22l-3-3m3 3 3-3M2 12l3-3m-3 3 3 3M22 12l-3-3m3 3-3 3" />
      </svg>
    </button>

    <button
      class="tool-btn"
      :class="{ active: store.mode === 'assemble' && store.assemblyTransformMode === 'rotate' && !store.assemblyPlaceOnFace && !store.assemblyPhysics }"
      title="Arrange: rotate part (R)"
      aria-label="Rotate part"
      aria-keyshortcuts="R"
      @click="selectTransform('rotate')"
    >
      <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">
        <path d="M20 11a8 8 0 1 0-2.35 5.65M20 4v7h-7" />
      </svg>
    </button>

    <button
      class="tool-btn"
      :class="{ active: store.mode === 'assemble' && store.assemblyPlaceOnFace }"
      :disabled="!store.fileName"
      title="Lay part on selected face (F)"
      aria-keyshortcuts="F"
      :aria-pressed="store.assemblyPlaceOnFace"
      @click="togglePlaceOnFace"
    >
      <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">
        <path d="M3 20h18M7 16l5-10 5 10H7Z" />
        <path d="m9 12 3 4 3-4" />
      </svg>
    </button>

    <button
      class="tool-btn"
      :class="{ active: store.mode === 'assemble' && store.assemblyPhysics }"
      :disabled="!store.fileName"
      title="Physics grab (P)"
      aria-keyshortcuts="P"
      :aria-pressed="store.assemblyPhysics"
      @click="togglePhysics"
    >
      <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">
        <path d="M12 3v4M5.6 5.6l2.8 2.8M3 12h4M5.6 18.4l2.8-2.8M12 21v-4M18.4 18.4l-2.8-2.8M21 12h-4M18.4 5.6l-2.8 2.8" />
        <circle cx="12" cy="12" r="3" />
      </svg>
    </button>

    <template v-if="showUtilities">
      <span class="tool-rail-spacer" />
      <span class="rail-divider utility-divider" />

      <button class="tool-btn utility-tool" :disabled="!store.canUndo" title="Undo (⌘Z)" @click="$emit('undo')">
        <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">
          <path d="M9 14 4 9l5-5" /><path d="M4 9h10.5a5.5 5.5 0 0 1 0 11H11" />
        </svg>
      </button>
      <button class="tool-btn utility-tool" :disabled="!store.canRedo" title="Redo (⌘⇧Z)" @click="$emit('redo')">
        <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">
          <path d="m15 14 5-5-5-5" /><path d="M20 9H9.5a5.5 5.5 0 0 0 0 11H13" />
        </svg>
      </button>
      <button class="tool-btn utility-tool" :disabled="!store.fileName" title="Fit model" @click="$emit('fit')">
        <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">
          <path d="M8 3H5a2 2 0 0 0-2 2v3M21 8V5a2 2 0 0 0-2-2h-3M3 16v3a2 2 0 0 0 2 2h3M16 21h3a2 2 0 0 0 2-2v-3" />
        </svg>
      </button>
    </template>
  </div>
</template>
