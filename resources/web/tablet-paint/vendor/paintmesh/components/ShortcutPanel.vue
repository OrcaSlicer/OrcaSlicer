<script setup lang="ts">
import { nextTick, onMounted, ref } from 'vue'

defineEmits<{ (e: 'close'): void }>()

const closeButton = ref<HTMLButtonElement | null>(null)

const groups = [
  {
    title: 'Arrange parts',
    shortcuts: [
      ['M', 'Move part'],
      ['R', 'Rotate part'],
      ['Y', 'Open Arrange'],
      ['P', 'Pick up parts'],
      ['Arrow keys', 'Move selected part 10 mm'],
      ['Shift + arrows', 'Move selected part 1 mm'],
      ['Ctrl + arrows', 'Move in camera space'],
      ['Esc', 'Deselect part'],
      ['Shift while dragging', 'Snap rotation every 15°'],
    ],
  },
  {
    title: 'Open and navigate',
    shortcuts: [
      ['1–9', 'Choose filament'],
      ['⌘/Ctrl + O', 'Open model'],
      ['⌘/Ctrl + G', 'Export print file'],
      ['⌘/Ctrl + Z', 'Undo'],
      ['⌘ + Shift + Z / Ctrl + Y', 'Redo'],
      ['⌘/Ctrl + 0', 'Fit view'],
      ['?', 'Show shortcuts'],
    ],
  },
  {
    title: 'PaintMesh tools',
    shortcuts: [
      ['B', 'Brush'],
      ['S', 'Sphere brush'],
      ['T', 'Triangle'],
      ['X', 'Height range'],
      ['F', 'Fill'],
      ['G', 'Gap fill'],
      ['E', 'Eraser'],
      ['L', 'Lasso'],
      ['I', 'Picker'],
      ['O / H', 'Select part; drag to orbit'],
      ['Space + drag', 'Temporarily pan camera'],
      ['Middle-drag', 'Pan camera'],
      ['W', 'Toggle wireframe'],
    ],
  },
] as const

onMounted(() => void nextTick(() => closeButton.value?.focus()))
</script>

<template>
  <div class="scene-import-backdrop" @click.self="$emit('close')">
    <section class="shortcut-dialog" v-modal="() => $emit('close')" role="dialog" aria-modal="true" aria-labelledby="shortcut-title">
      <div class="shortcut-head">
        <div>
          <h2 id="shortcut-title">Keyboard shortcuts</h2>
        </div>
        <button ref="closeButton" class="btn small" @click="$emit('close')">Close</button>
      </div>
      <div class="shortcut-groups">
        <section v-for="group in groups" :key="group.title" class="shortcut-group">
          <h3>{{ group.title }}</h3>
          <div v-for="shortcut in group.shortcuts" :key="shortcut[0]" class="shortcut-row">
            <kbd>{{ shortcut[0] }}</kbd>
            <span>{{ shortcut[1] }}</span>
          </div>
        </section>
      </div>
    </section>
  </div>
</template>
