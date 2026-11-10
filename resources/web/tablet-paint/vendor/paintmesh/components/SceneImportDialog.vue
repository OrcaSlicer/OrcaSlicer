<script setup lang="ts">
import { nextTick, onMounted, ref } from 'vue'

defineProps<{
  currentName: string
  droppedName: string
}>()

defineEmits<{
  (e: 'choose', action: 'add' | 'replace' | 'cancel'): void
}>()

const addButton = ref<HTMLButtonElement | null>(null)

onMounted(() => {
  void nextTick(() => addButton.value?.focus())
})
</script>

<template>
  <div class="scene-import-backdrop">
    <section
      class="scene-import-dialog" v-modal="() => $emit('choose', 'cancel')"
      role="dialog"
      aria-modal="true"
      aria-labelledby="scene-import-title"
      aria-describedby="scene-import-description"
    >
      <div class="scene-import-icon" aria-hidden="true"><strata-icon name="plus"></strata-icon></div>
      <h2 id="scene-import-title">Add {{ droppedName }} to this scene?</h2>
      <p id="scene-import-description" class="scene-import-lead">
        {{ currentName }} is already open. Choose what happens to current work.
      </p>

      <div class="scene-import-actions">
        <button ref="addButton" class="scene-import-choice primary-choice" @click="$emit('choose', 'add')">
          <span class="scene-import-choice-title">Add to scene</span>
          <span class="scene-import-choice-detail">Keep current objects and paint. Add dropped model to active plate.</span>
        </button>
        <button class="scene-import-choice replace-choice" @click="$emit('choose', 'replace')">
          <span class="scene-import-choice-title">Replace scene</span>
          <span class="scene-import-choice-detail">Close current scene and open dropped model.</span>
        </button>
      </div>

      <button class="scene-import-cancel" @click="$emit('choose', 'cancel')">Cancel</button>
    </section>
  </div>
</template>
