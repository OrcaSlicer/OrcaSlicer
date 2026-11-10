<script setup lang="ts">
import { store, type Tool } from '../store.ts'

defineEmits<{
  (e: 'undo'): void
  (e: 'redo'): void
  (e: 'fit'): void
}>()

interface RailTool {
  id: Tool
  title: string
  paths: string[]
  /** Drawn with a dashed stroke, e.g. the lasso's marching-ants loop. */
  dashPaths?: string[]
}

const tools: RailTool[] = [
  {
    id: 'brush',
    title: 'Brush — screen-size, front faces only (B)',
    paths: [
      'm9.06 11.9 8.07-8.06a2.85 2.85 0 1 1 4.03 4.03l-8.06 8.08',
      'M7.07 14.94c-1.66 0-3 1.35-3 3.02 0 1.33-2.5 1.52-2 2.02 1.08 1.1 2.49 2.02 4 2.02 2.2 0 4-1.8 4-4.04a3.01 3.01 0 0 0-3-3.02z',
    ],
  },
  {
    id: 'sphere',
    title: 'Sphere — mm radius, paints through the model (S)',
    paths: [
      'M12 2a10 10 0 1 0 0 20 10 10 0 0 0 0-20z',
      'M12 2a15.3 15.3 0 0 1 4 10 15.3 15.3 0 0 1-4 10 15.3 15.3 0 0 1-4-10 15.3 15.3 0 0 1 4-10z',
      'M2 12h20',
    ],
  },
  {
    id: 'triangle',
    title: 'Triangle — paint one triangle (T)',
    paths: ['M12 3 2.5 20h19L12 3Z', 'm17 4 4 4', 'm17 8 4-4'],
  },
  {
    id: 'height',
    title: 'Height range — paint a horizontal band (X)',
    paths: ['M7 4h10', 'M7 20h10', 'M12 4v16', 'm9 7 3-3 3 3', 'm9 17 3 3 3-3'],
  },
  {
    id: 'fill',
    title: 'Fill — stops at paint boundaries and sharp edges. Outline first, then fill inside (F)',
    paths: [
      'm19 11-8-8-8.6 8.6a2 2 0 0 0 0 2.8l5.2 5.2c.8.8 2 .8 2.8 0L19 11Z',
      'm5 2 5 5',
      'M2 13h15',
      'M22 20a2 2 0 1 1-4 0c0-1.6 1.7-2.4 2-4 .3 1.6 2 2.4 2 4Z',
    ],
  },
  {
    id: 'region',
    title: 'Smart region — preview and paint one crease-bounded surface (U)',
    paths: [
      'M4 7.5 9 4l5 2 6-2v12l-6 4-5-2-5 2V7.5Z',
      'M9 4v14M14 6v14',
    ],
  },
  {
    id: 'gap',
    title: 'Gap fill — merge tiny color islands into neighbors (G)',
    paths: ['M3 4h8v7H3V4Z', 'M13 13h8v7h-8v-7Z', 'm11 8 2 2', 'm13 8-2 2'],
  },
  {
    id: 'lasso',
    title: 'Lasso — draw a loop, everything visible inside gets painted (L)',
    paths: [
      'M7.5 14.6c-.9 1.5-1.4 3-1.4 4.2 0 1.2.6 2.1 1.6 2.3',
      'M9.4 21.1a1.4 1.4 0 1 1-2.7.5 1.4 1.4 0 0 1 2.7-.5Z',
    ],
    dashPaths: ['M12 3.2c4.6 0 8.3 2.6 8.3 5.8s-3.7 5.8-8.3 5.8-8.3-2.6-8.3-5.8S7.4 3.2 12 3.2Z'],
  },
  {
    id: 'picker',
    title: 'Eyedropper — sample a painted color (I)',
    paths: [
      'm2 22 1-1h3l9-9',
      'M3 21v-3l9-9',
      'm15 6 3.4-3.4a2.1 2.1 0 1 1 3 3L18 9l.4.4a1 1 0 1 1-2.8 2.8l-6.8-6.8a1 1 0 1 1 2.8-2.8l.4.4Z',
    ],
  },
  {
    id: 'eraser',
    title: 'Eraser (E)',
    paths: [
      'm7 21-4.3-4.3c-1-1-1-2.5 0-3.4l9.6-9.6c1-1 2.5-1 3.4 0l5.6 5.6c1 1 1 2.5 0 3.4L13 21',
      'M22 21H7',
      'm5 11 9 9',
    ],
  },
]

const objectSelectPaths = [
  'M5 3.5 18.5 10l-6 2.2L10.2 18 5 3.5Z',
  'm13.5 14.5 2 2',
  'M17 13.5 20.5 17 17 20.5 13.5 17 17 13.5Z',
]

function selectTool(id: Tool): void {
  if (store.paintLayerLocked || !store.paintLayerVisible) return
  store.tool = id
  store.mode = 'paint'
}

function selectObjects(): void {
  store.mode = 'orbit'
}
</script>

<template>
  <div class="tool-rail" aria-label="Paint tools">
    <span v-if="store.layoutView === 'assembly'" class="rail-group-label">Paint</span>
    <button
      class="tool-btn"
      :class="{ active: store.mode === 'orbit' }"
      title="Select parts / camera (O or H). Click a part to inspect it; drag to orbit."
      aria-label="Select parts or orbit camera"
      aria-keyshortcuts="O H"
      @click="selectObjects"
    >
      <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">
        <path v-for="(d, i) in objectSelectPaths" :key="i" :d="d" />
      </svg>
    </button>

    <span class="rail-divider" />

    <button
      v-for="tool in tools"
      :key="tool.id"
      class="tool-btn"
      :class="{ active: store.mode === 'paint' && store.tool === tool.id }"
      :disabled="store.paintLayerLocked || !store.paintLayerVisible"
      :title="tool.title"
      :aria-label="tool.title"
      @click="selectTool(tool.id)"
    >
      <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">
        <path v-for="(d, i) in tool.paths" :key="i" :d="d" />
        <path v-for="(d, i) in tool.dashPaths ?? []" :key="`dash-${i}`" :d="d" stroke-dasharray="3 2.5" />
      </svg>
    </button>

    <span class="tool-rail-spacer" />
    <span class="rail-divider utility-divider" />

    <button class="tool-btn utility-tool" :disabled="!store.canUndo" title="Undo (⌘Z)" @click="$emit('undo')">
      <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">
        <path d="M9 14 4 9l5-5" />
        <path d="M4 9h10.5a5.5 5.5 0 0 1 5.5 5.5A5.5 5.5 0 0 1 14.5 20H11" />
      </svg>
    </button>
    <button class="tool-btn utility-tool" :disabled="!store.canRedo" title="Redo (⌘⇧Z)" @click="$emit('redo')">
      <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">
        <path d="m15 14 5-5-5-5" />
        <path d="M20 9H9.5A5.5 5.5 0 0 0 4 14.5 5.5 5.5 0 0 0 9.5 20H13" />
      </svg>
    </button>
    <button class="tool-btn utility-tool" :disabled="!store.fileName" title="Fit model" @click="$emit('fit')">
      <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">
        <path d="M8 3H5a2 2 0 0 0-2 2v3M21 8V5a2 2 0 0 0-2-2h-3M3 16v3a2 2 0 0 0 2 2h3M16 21h3a2 2 0 0 0 2-2v-3" />
      </svg>
    </button>
  </div>
</template>
