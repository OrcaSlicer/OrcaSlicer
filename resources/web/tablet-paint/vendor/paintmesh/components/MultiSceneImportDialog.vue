<script setup lang="ts">
import { nextTick, onMounted, ref } from 'vue'
import type { BatchLayoutMode } from '../core/threemf/merge.ts'

const props = defineProps<{
  fileCount: number
  hasCurrentScene: boolean
  currentName: string
}>()

const emit = defineEmits<{
  (e: 'choose', choice: { layout: BatchLayoutMode; scope: 'add' | 'replace' }): void
  (e: 'cancel'): void
}>()

const scope = ref<'add' | 'replace'>(props.hasCurrentScene ? 'add' : 'replace')
const assemblyButton = ref<HTMLButtonElement | null>(null)

onMounted(() => {
  void nextTick(() => assemblyButton.value?.focus())
})
</script>

<template>
  <div class="scene-import-backdrop">
    <section
      class="scene-import-dialog batch-import-dialog" v-modal="() => $emit('cancel')"
      role="dialog"
      aria-modal="true"
      aria-labelledby="batch-import-title"
      aria-describedby="batch-import-description"
    >
      <div class="scene-import-icon batch" aria-hidden="true">{{ fileCount }}</div>
      <h2 id="batch-import-title">Import {{ fileCount }} models</h2>
      <p id="batch-import-description" class="scene-import-lead">
        Choose how to arrange dropped files. New groups get 4 mm spacing and never overlap.
      </p>

      <fieldset v-if="hasCurrentScene" class="batch-import-scope">
        <legend>Current scene</legend>
        <label :class="{ selected: scope === 'add' }">
          <input v-model="scope" type="radio" value="add" />
          <span><strong>Keep current scene</strong><small>Add beside objects in {{ currentName }}.</small></span>
        </label>
        <label :class="{ selected: scope === 'replace' }">
          <input v-model="scope" type="radio" value="replace" />
          <span><strong>Replace current scene</strong><small>Close current models and unsaved paint.</small></span>
        </label>
      </fieldset>

      <div class="scene-import-actions">
        <button
          ref="assemblyButton"
          class="scene-import-choice primary-choice"
          @click="emit('choose', { layout: 'assembly', scope })"
        >
          <span class="scene-import-choice-title">Build assembly</span>
          <span class="scene-import-choice-detail">
            Keep each model together and arrange them side by side.
          </span>
        </button>
        <button class="scene-import-choice" @click="emit('choose', { layout: 'pieces', scope })">
          <span class="scene-import-choice-title">Add individual pieces</span>
          <span class="scene-import-choice-detail">
            Spread the parts out so you can work on them separately.
          </span>
        </button>
      </div>

      <button class="scene-import-cancel" @click="emit('cancel')">Cancel</button>
    </section>
  </div>
</template>
