<script setup lang="ts">
import { computed, nextTick, onMounted, ref } from 'vue'

const props = defineProps<{ fileName: string }>()

defineEmits<{
  (e: 'choose', action: 'save' | 'discard' | 'cancel'): void
}>()

const saveButton = ref<HTMLButtonElement | null>(null)
const displayFileName = computed(() => {
  const name = props.fileName.trim() || 'Untitled project'
  const maxLength = 54
  if (name.length <= maxLength) return name
  const tailLength = 18
  return `${name.slice(0, maxLength - tailLength - 1)}…${name.slice(-tailLength)}`
})

onMounted(() => {
  void nextTick(() => saveButton.value?.focus())
})
</script>

<template>
  <div class="scene-import-backdrop">
    <section
      class="scene-import-dialog unsaved-changes-dialog" v-modal="() => $emit('choose', 'cancel')"
      role="alertdialog"
      aria-modal="true"
      aria-labelledby="unsaved-title"
      aria-describedby="unsaved-file-name unsaved-description"
    >
      <div class="scene-import-icon" aria-hidden="true"><strata-icon name="save"></strata-icon></div>
      <h2 id="unsaved-title">Save changes?</h2>
      <p
        id="unsaved-file-name"
        class="unsaved-file-name"
        :title="fileName"
        :aria-label="`Current file: ${fileName}`"
      >{{ displayFileName }}</p>
      <p id="unsaved-description" class="scene-import-lead">
        Your changes haven’t been saved.
      </p>

      <div class="scene-import-actions">
        <button ref="saveButton" class="scene-import-choice primary-choice" @click="$emit('choose', 'save')">
          <span class="scene-import-choice-title">Save project</span>
          <span class="scene-import-choice-detail">Keep editing this project later, then continue.</span>
        </button>
        <button class="scene-import-choice replace-choice" @click="$emit('choose', 'discard')">
          <span class="scene-import-choice-title">Discard changes</span>
          <span class="scene-import-choice-detail">Continue and permanently lose this work.</span>
        </button>
      </div>

      <button class="scene-import-cancel" @click="$emit('choose', 'cancel')">Keep editing</button>
    </section>
  </div>
</template>
