<script setup lang="ts">
import { computed } from 'vue'
import { store } from '../store.ts'

const emit = defineEmits<{
  (e: 'snap'): void
  (e: 'align'): void
  (e: 'toggle-lock'): void
  (e: 'reset-selected'): void
  (e: 'reset-all'): void
  (e: 'transform'): void
  (e: 'save-pose'): void
  (e: 'load-pose', id: number | null): void
  (e: 'remove-pose'): void
  (e: 'test-continuity'): void
  (e: 'done'): void
}>()

const axes = ['x', 'y', 'z'] as const

const selected = computed(() =>
  store.instanceOptions.find((option) => option.index === store.assemblySelectedInstance)
)

const selectedLocked = computed(() =>
  store.assemblySelectedInstance !== null &&
  store.assemblyLockedInstances.includes(store.assemblySelectedInstance)
)

const transformDisabled = computed(() =>
  !selected.value || selectedLocked.value || store.assemblyPlaceOnFace || store.assemblyPhysics
)

const activeGuideCount = computed(() => [
  store.assemblySnap,
  store.assemblyGuides,
  store.assemblyGuideSnap,
  store.assemblyGhost,
].filter(Boolean).length)
</script>

<template>
  <section class="palette-panel assembly-panel" aria-label="Assembly mode">
    <header class="assembly-head">
      <div class="assembly-head-copy">
        <div class="palette-title">Assemble</div>
        <div class="palette-note">Arrange your parts to position artwork across them.</div>
      </div>
      <button class="btn small primary assembly-done" @click="emit('done')">Done</button>
    </header>

    <div class="assembly-part-row" :class="{ empty: !selected }">
      <select v-model.number="store.assemblySelectedInstance" class="assembly-part-select" aria-label="Selected part">
        <option :value="null">Select part</option>
        <option v-for="option in store.instanceOptions" :key="option.index" :value="option.index">
          {{ option.label }}
        </option>
      </select>
      <button
        class="assembly-icon-button"
        :class="{ active: selectedLocked }"
        :disabled="!selected"
        :title="selectedLocked ? 'Unlock part' : 'Lock part'"
        :aria-label="selectedLocked ? 'Unlock selected part' : 'Lock selected part'"
        :aria-pressed="selectedLocked"
        @click="emit('toggle-lock')"
      >
        <svg v-if="selectedLocked" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">
          <rect x="5" y="10" width="14" height="10" rx="3" />
          <path d="M8 10V7a4 4 0 0 1 8 0v3" />
        </svg>
        <svg v-else viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">
          <rect x="5" y="10" width="14" height="10" rx="3" />
          <path d="M9 10V7a4 4 0 0 1 7.6-1.7" />
        </svg>
      </button>
    </div>

    <div class="assembly-transform-card" :class="{ disabled: transformDisabled }">
      <div class="assembly-transform-head">
        <strong>{{ store.assemblyTransformMode === 'translate' ? 'Position' : 'Rotation' }}</strong>
        <span>{{ store.assemblyTransformMode === 'translate' ? 'mm' : 'degrees' }}</span>
      </div>
      <div v-if="!selected" class="assembly-empty-transform">
        Select a part to edit its exact position and rotation.
      </div>
      <div v-else-if="store.assemblyTransformMode === 'translate'" class="assembly-axis-grid">
        <label v-for="axis in axes" :key="`position-${axis}`">
          <span>{{ axis.toUpperCase() }}</span>
          <input
            v-model.number="store.assemblyTransform.positionMm[axis]"
            type="number"
            step="0.1"
            :disabled="transformDisabled"
            @change="emit('transform')"
          />
        </label>
      </div>
      <div v-else class="assembly-axis-grid">
        <label v-for="axis in axes" :key="`rotation-${axis}`">
          <span>{{ axis.toUpperCase() }}</span>
          <input
            v-model.number="store.assemblyTransform.rotationDeg[axis]"
            type="number"
            step="1"
            :disabled="transformDisabled"
            @change="emit('transform')"
          />
        </label>
      </div>
      <p v-if="selected" class="assembly-context-hint">
        {{ store.assemblyTransformMode === 'rotate' ? 'Hold Shift for 15° steps.' : 'Drag arrows or edit exact values.' }}
      </p>
    </div>

    <div class="assembly-quick-actions">
      <button class="assembly-compact-action" :disabled="transformDisabled" @click="emit('snap')">
        <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round">
          <path d="M4 8h5v5H4zM15 11h5v5h-5zM9 10.5l6 3" />
        </svg>
        Contact snap
      </button>
      <button class="assembly-compact-action" :disabled="transformDisabled" @click="emit('align')">
        <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round">
          <path d="M4 5h16M7 9v10M17 9v10M4 15h16" />
        </svg>
        Face align
      </button>
    </div>

    <div v-if="store.assemblyPlaceOnFace" class="assembly-mode-note place-on-face-note">
      Click face to lay that part on build plate. Esc cancels.
    </div>
    <div v-else-if="store.assemblyPhysics" class="assembly-mode-note">
      Grab surface, release to drop. Shift-release freezes.
    </div>

    <details class="assembly-disclosure">
      <summary>
        <span>Snapping &amp; guides</span>
        <span class="assembly-summary-meta">{{ activeGuideCount }} on <i /></span>
      </summary>
      <div class="assembly-disclosure-body">
        <label class="assembly-switch-row">
          <span><strong>Magnetic snap</strong><small>Find contact after drag</small></span>
          <input v-model="store.assemblySnap" type="checkbox" role="switch" />
        </label>
        <label class="assembly-switch-row">
          <span><strong>Face lines</strong><small>Show projected edge guides</small></span>
          <input v-model="store.assemblyGuides" type="checkbox" role="switch" />
        </label>
        <label class="assembly-switch-row" :class="{ disabled: !store.assemblyGuides }">
          <span><strong>Snap to face lines</strong><small>Align X/Y while dragging</small></span>
          <input v-model="store.assemblyGuideSnap" type="checkbox" role="switch" :disabled="!store.assemblyGuides" />
        </label>
        <label class="assembly-switch-row">
          <span><strong>Ghost other parts</strong><small>See through surrounding geometry</small></span>
          <input v-model="store.assemblyGhost" type="checkbox" role="switch" />
        </label>
      </div>
    </details>

    <details class="assembly-disclosure">
      <summary>
        <span>Saved poses</span>
        <span class="assembly-summary-meta">{{ store.assemblyPoses.length }} saved <i /></span>
      </summary>
      <div class="assembly-disclosure-body assembly-pose-body">
        <select
          class="assembly-part-select assembly-pose-select"
          :value="store.activeAssemblyPoseId"
          @change="emit('load-pose', Number(($event.target as HTMLSelectElement).value) || null)"
        >
          <option value="">Current unsaved pose</option>
          <option v-for="pose in store.assemblyPoses" :key="pose.id" :value="pose.id">{{ pose.name }}</option>
        </select>
        <div class="assembly-two-up">
          <button class="btn small primary" @click="emit('save-pose')">Save pose</button>
          <button class="btn small" :disabled="store.activeAssemblyPoseId === null" @click="emit('remove-pose')">Delete</button>
        </div>
      </div>
    </details>

    <details class="assembly-disclosure" :open="Boolean(store.assemblyContinuityMessage)">
      <summary>
        <span>Seam preview</span>
        <span class="assembly-summary-meta">Inspect artwork <i /></span>
      </summary>
      <div class="assembly-disclosure-body">
        <label class="assembly-explode-row">
          <span><strong>Explode</strong><b>{{ Math.round(store.assemblyExplode * 100) }}%</b></span>
          <input v-model.number="store.assemblyExplode" type="range" min="0" max="1" step="0.01" />
        </label>
        <label class="assembly-switch-row">
          <span><strong>Registration marks</strong><small>Crosses on matching faces</small></span>
          <input v-model="store.assemblyRegistrationMarks" type="checkbox" role="switch" />
        </label>
        <button class="assembly-secondary-action" @click="emit('test-continuity')">Test seam continuity</button>
        <div v-if="store.assemblyContinuityMessage" class="assembly-result">{{ store.assemblyContinuityMessage }}</div>
      </div>
    </details>

    <footer class="assembly-footer">
      <button class="assembly-text-action" :disabled="!selected" @click="emit('reset-selected')">Reset part</button>
      <button class="assembly-text-action" :disabled="store.instanceOptions.length === 0" @click="emit('reset-all')">Reset assembly</button>
    </footer>
  </section>
</template>
