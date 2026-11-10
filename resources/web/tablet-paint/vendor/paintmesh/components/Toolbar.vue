<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, ref } from 'vue'
import type { WorkspaceRegion } from '../core/workspace.ts'
import { store } from '../store.ts'
import { lockup } from '@strata/shell/brand'

const brandLockup = lockup({ size: 20 })

defineProps<{ objectsOpen: boolean; controlsOpen: boolean }>()

const emit = defineEmits<{
  (e: 'open'): void
  (e: 'export'): void
  (e: 'save-project'): void
  (e: 'subdivide'): void
  (e: 'reduce'): void
  (e: 'clear-all'): void
  (e: 'smart'): void
  (e: 'objects'): void
  (e: 'controls'): void
  (e: 'shortcuts'): void
}>()

const openMenu = ref<'document' | 'overflow' | null>(null)
const SUBDIVIDE_CAP = 2_000_000

const documentLabel = computed(() => store.fileName
  ? `PaintMesh · ${store.fileName}${store.documentDirty ? ' · Unsaved changes' : ''}`
  : 'PaintMesh · No model open'
)

const refineMeshHint = computed(() => {
  if (!store.fileName) return 'Open a model first'
  if (store.subdividedCount > 0) return 'Already refined'
  if (store.triangleCount * 4 > SUBDIVIDE_CAP) return 'Too dense to refine safely'
  return 'Add detail for finer painting'
})

function toggleMenu(menu: 'document' | 'overflow'): void {
  openMenu.value = openMenu.value === menu ? null : menu
}

function closeMenus(): void {
  const focused = document.activeElement
  if (focused instanceof Element && focused.closest('.workspace-popover')) {
    focused.closest('.workspace-menu-wrap')?.querySelector<HTMLButtonElement>(':scope > button')?.focus()
  }
  openMenu.value = null
}

function run(action: () => void): void {
  closeMenus()
  action()
}

function onWindowKeyDown(event: KeyboardEvent): void {
  if (event.key === 'Escape') closeMenus()
}

function visibleItems(region: WorkspaceRegion) {
  return store.workspace.regions[region].filter((item) => !store.workspace.hidden.includes(item))
}

onMounted(() => window.addEventListener('keydown', onWindowKeyDown))
onBeforeUnmount(() => window.removeEventListener('keydown', onWindowKeyDown))
</script>

<template>
  <header class="toolbar workspace-toolbar">
    <button
      v-if="openMenu"
      class="workspace-menu-scrim"
      tabindex="-1"
      aria-hidden="true"
      @click="closeMenus"
    />

    <div class="toolbar-zone toolbar-brand">
      <a class="lockup strata-home" href="/" aria-label="Back to Strata Print Works">
        <span class="strata-lockup-art" aria-hidden="true" v-html="brandLockup" />
        <span class="prod">PaintMesh</span>
      </a>
    </div>
    <div class="toolbar-zone toolbar-leading">
      <template v-for="item in visibleItems('topLeading')" :key="item">
        <div v-if="item === 'document'" class="workspace-menu-wrap">
          <button
            class="document-trigger"
            :class="{ active: openMenu === 'document' }"
            :aria-label="documentLabel"
            aria-haspopup="menu"
            :aria-expanded="openMenu === 'document'"
            @click="toggleMenu('document')"
          >
            <span class="document-trigger-copy">
              <small class="document-file-row">
                <span class="document-filename">{{ store.fileName ?? 'No model open' }}</span>
                <span v-if="store.fileName && store.documentDirty" class="document-dirty-status">Unsaved</span>
              </small>
              <span v-if="store.fileName" class="document-save-hint">Save project to keep your work.</span>
            </span>
            <svg class="menu-chevron" viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.6">
              <path d="m4 6 4 4 4-4" />
            </svg>
          </button>

          <div v-if="openMenu === 'document'" class="workspace-popover document-popover" role="menu">
            <div class="workspace-popover-head">
              <strong>{{ store.fileName ?? 'PaintMesh' }}</strong>
              <span v-if="store.fileName">{{ store.documentDirty ? 'Save to keep your changes' : 'Your project is ready to edit' }}</span>
              <span v-else>Start with 3MF or STL</span>
            </div>
            <button role="menuitem" @click="run(() => emit('open'))">
              <strata-icon class="menu-item-icon" name="folder-open"></strata-icon>
              <span><strong>Open model</strong><small>3MF or STL · ⌘O</small></span>
            </button>
            <button role="menuitem" :disabled="!store.fileName" @click="run(() => emit('save-project'))">
              <strata-icon class="menu-item-icon" name="download"></strata-icon>
              <span><strong>Save project</strong><small>Keep your paint and artwork editable</small></span>
            </button>
          </div>
        </div>
      </template>
    </div>

    <div class="toolbar-zone toolbar-trailing">
      <button class="top-action painting-controls-action" :class="{ active: controlsOpen }"
        :aria-label="controlsOpen ? 'Hide painting controls' : 'Show painting controls'"
        :aria-expanded="controlsOpen" aria-controls="painting-controls" @click="$emit('controls')">
        <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" aria-hidden="true">
          <path d="M4 7h16M4 17h16M9 4v6M15 14v6" />
        </svg>
      </button>
      <template v-for="item in visibleItems('topTrailing')" :key="item">
        <button
          v-if="item === 'objects'"
          class="top-action object-top-action"
          :class="{ active: objectsOpen }"
          :disabled="!store.fileName"
          title="Select parts"
          aria-label="Select parts"
          @click="$emit('objects')"
        >
          <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.7" stroke-linejoin="round">
            <path d="m12 3 8 4.5v9L12 21l-8-4.5v-9L12 3Z" />
            <path d="m4 7.5 8 4.5 8-4.5M12 12v9" />
          </svg>
          <span class="object-action-label">Parts</span>
          <span v-if="store.paintLockedInstances.length" class="top-action-badge">{{ store.paintLockedInstances.length }}</span>
        </button>

        <button
          v-else-if="item === 'export'"
          class="top-action export-action"
          :disabled="!store.fileName"
          :title="store.toolCostEstimate && store.toolCostEstimate.estimatedSwaps > 0
            ? `Export painted 3MF · ~${store.toolCostEstimate.estimatedSwaps} swaps, ${store.toolCostEstimate.estimatedPurgeGrams}g purge`
            : 'Export print file (⌘/Ctrl+E)'"
          aria-label="Export print file"
          @click="$emit('export')"
        >
          <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">
            <path d="M12 3v12" />
            <path d="m7 8 5-5 5 5" />
            <path d="M5 13v6a2 2 0 0 0 2 2h10a2 2 0 0 0 2-2v-6" />
          </svg>
          <span>Export print file</span>
          <span
            v-if="store.toolCostEstimate && store.toolCostEstimate.estimatedSwaps > 0"
            class="export-cost-inline"
          >{{ store.toolCostEstimate.estimatedSwaps > 999 ? '999+' : store.toolCostEstimate.estimatedSwaps }} swaps</span>
        </button>

        <div v-else-if="item === 'overflow'" class="workspace-menu-wrap">
          <button
            class="top-action icon-only"
            :class="{ active: openMenu === 'overflow' }"
            title="More"
            aria-label="More actions"
            aria-haspopup="menu"
            :aria-expanded="openMenu === 'overflow'"
            @click="toggleMenu('overflow')"
          >
            <svg viewBox="0 0 24 24" fill="currentColor" aria-hidden="true">
              <circle cx="5" cy="12" r="1.7" />
              <circle cx="12" cy="12" r="1.7" />
              <circle cx="19" cy="12" r="1.7" />
            </svg>
          </button>

          <div v-if="openMenu === 'overflow'" class="workspace-popover overflow-popover" role="menu">
            <div class="workspace-popover-label">View</div>
            <button role="menuitemcheckbox" :aria-checked="store.wireframe" :disabled="!store.fileName" @click="store.wireframe = !store.wireframe">
              <span class="menu-check">{{ store.wireframe ? '✓' : '' }}</span>
              <span><strong>Show wireframe</strong><small>Inspect your model’s surface · W</small></span>
            </button>
            <button role="menuitemcheckbox" :aria-checked="store.sectionView" :disabled="!store.fileName" @click="store.sectionView = !store.sectionView">
              <span class="menu-check">{{ store.sectionView ? '✓' : '' }}</span>
              <span><strong>Section view</strong><small>Clip model horizontally</small></span>
            </button>
            <label v-if="store.sectionView" class="overflow-slider">
              <span>Section {{ Math.round(store.sectionRatio * 100) }}%</span>
              <input v-model.number="store.sectionRatio" type="range" min="0.02" max="1" step="0.01" />
            </label>

            <div class="workspace-popover-label">Model</div>
            <button role="menuitem" :disabled="!store.fileName || store.triangleCount < 8" @click="run(() => emit('reduce'))">
              <strata-icon class="menu-item-icon" name="minimize-2"></strata-icon><span><strong>Simplify model</strong><small>Make a large model easier to edit</small></span>
            </button>
            <button
              role="menuitem"
              :disabled="!store.fileName || store.subdividedCount > 0 || store.triangleCount * 4 > SUBDIVIDE_CAP"
              @click="run(() => emit('subdivide'))"
            >
              <strata-icon class="menu-item-icon" name="maximize-2"></strata-icon><span><strong>Refine model</strong><small>{{ refineMeshHint }}</small></span>
            </button>
            <button role="menuitem" :disabled="!store.fileName" @click="run(() => emit('smart'))">
              <strata-icon class="menu-item-icon" name="sparkles"></strata-icon><span><strong>Surface effects</strong><small>Shade crevices and trace sharp edges</small></span>
            </button>

            <div class="workspace-popover-label">Help</div>
            <button role="menuitem" @click="run(() => emit('shortcuts'))">
              <strata-icon class="menu-item-icon" name="keyboard"></strata-icon><span><strong>Keyboard shortcuts</strong><small>Orca-compatible keys</small></span>
            </button>
            <button class="danger-menu-item" role="menuitem" :disabled="!store.fileName" @click="run(() => emit('clear-all'))">
              <strata-icon class="menu-item-icon" name="trash-2"></strata-icon><span><strong>Clear all paint</strong><small>Undo remains available</small></span>
            </button>
          </div>
        </div>
      </template>
    </div>
  </header>
</template>
