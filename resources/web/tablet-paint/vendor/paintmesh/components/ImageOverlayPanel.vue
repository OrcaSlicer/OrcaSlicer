<script setup lang="ts">
import { computed } from 'vue'
import { store, type ImageLayerSet, type ImageOverlay } from '../store.ts'

const emit = defineEmits<{
  (e: 'add'): void
  (e: 'new-set'): void
  (e: 'remove', id: number): void
  (e: 'remove-set', id: number): void
  (e: 'reframe'): void
  (e: 'pin-surface'): void
  (e: 'make-planar'): void
  (e: 'add-text'): void
  (e: 'edit-text', id: number): void
  (e: 'begin-edit'): void
  (e: 'end-edit', label?: string): void
  (e: 'toggle-layer', id: number): void
  (e: 'toggle-layer-lock', id: number): void
  (e: 'toggle-set', id: number): void
  (e: 'move-layer', id: number, direction: -1 | 1): void
  (e: 'toggle-paint'): void
  (e: 'toggle-paint-lock'): void
}>()

const active = computed(() =>
  store.imageOverlays.find((overlay) => overlay.id === store.activeImageOverlayId)
)

const setsTopFirst = computed(() =>
  [...store.imageLayerSets].reverse().map((set) => ({
    set,
    layers: store.imageOverlays.filter((overlay) => overlay.setId === set.id).reverse(),
  }))
)

function select(overlay: ImageOverlay): void {
  store.activeImageOverlayId = overlay.id
  store.activeImageLayerSetId = overlay.setId
}

function selectSet(set: ImageLayerSet): void {
  store.activeImageLayerSetId = set.id
  const current = active.value
  if (current?.setId === set.id) return
  store.activeImageOverlayId = [...store.imageOverlays].reverse().find((layer) => layer.setId === set.id)?.id ?? null
}

function resetTransform(): void {
  const overlay = active.value
  if (!overlay) return
  emit('begin-edit')
  overlay.opacity = 0.7
  overlay.scale = 1
  overlay.rotationDeg = 0
  overlay.offsetX = 0
  overlay.offsetY = 0
  overlay.repeat = false
  overlay.mirror = false
  emit('end-edit', 'Reset image layer')
}

function beginEdit(): void {
  emit('begin-edit')
}

function endEdit(label = 'Edit image layer'): void {
  emit('end-edit', label)
}
</script>

<template>
  <section class="palette-panel image-overlay-panel layers-sidebar" aria-label="Layers">
    <div class="layers-sidebar-head">
      <div class="image-panel-head"><h2 class="palette-title">Layers</h2></div>
      <div class="image-panel-actions">
        <button class="btn" @click="emit('new-set')">New set</button>
        <button class="btn" @click="emit('add-text')">Text</button>
        <button class="btn primary" @click="emit('add')">Add image</button>
      </div>
    </div>

    <div v-if="setsTopFirst.length === 0" class="image-empty">
      Add an image, then position it on your model.
    </div>

    <div v-else class="image-set-list">
      <section
        v-for="group in setsTopFirst"
        :key="group.set.id"
        class="image-set"
        :class="{ active: group.set.id === store.activeImageLayerSetId }"
        @click="selectSet(group.set)"
      >
        <div class="image-set-head">
          <button
            class="image-layer-action"
            :title="group.set.visible ? 'Hide set' : 'Show set'"
            :aria-label="group.set.visible ? 'Hide set' : 'Show set'"
            @click.stop="emit('toggle-set', group.set.id)"
          >
            <svg v-if="group.set.visible" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8">
              <path d="M2.5 12s3.5-6 9.5-6 9.5 6 9.5 6-3.5 6-9.5 6-9.5-6-9.5-6Z" />
              <circle cx="12" cy="12" r="2.5" />
            </svg>
            <svg v-else viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8">
              <path d="m3 3 18 18M10.6 6.1A9.5 9.5 0 0 1 12 6c6 0 9.5 6 9.5 6a15.3 15.3 0 0 1-2.2 2.8" />
            </svg>
          </button>
          <input
            v-model="group.set.name"
            class="image-set-name"
            aria-label="Layer set name"
            @click.stop
            @focus="beginEdit"
            @change="endEdit('Rename layer set')"
            @blur="endEdit('Rename layer set')"
          />
          <span class="image-set-count">{{ group.layers.length }}</span>
          <button
            class="image-layer-action remove"
            title="Delete set and images"
            aria-label="Delete set and images"
            @click.stop="emit('remove-set', group.set.id)"
          >
            <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8">
              <path d="M4 7h16M9 7V4h6v3M7 7l1 14h8l1-14" />
            </svg>
          </button>
        </div>

        <div v-if="group.layers.length" class="image-layer-list">
          <div
            v-for="overlay in group.layers"
            :key="overlay.id"
            class="image-layer"
            :class="{ active: overlay.id === store.activeImageOverlayId }"
            @click.stop="select(overlay)"
          >
            <img :src="overlay.url" alt="" class="image-thumb" />
            <span class="image-layer-name" :title="overlay.name">{{ overlay.name }}</span>
            <button
              class="image-layer-action layer-order"
              title="Move layer down"
              aria-label="Move layer down"
              @click.stop="emit('move-layer', overlay.id, -1)"
            ><strata-icon name="chevron-down"></strata-icon></button>
            <button
              class="image-layer-action layer-order"
              title="Move layer up"
              aria-label="Move layer up"
              @click.stop="emit('move-layer', overlay.id, 1)"
            ><strata-icon name="chevron-up"></strata-icon></button>
            <button
              class="image-layer-action"
              :class="{ active: overlay.locked }"
              :title="overlay.locked ? 'Unlock layer' : 'Lock layer'"
              :aria-label="overlay.locked ? 'Unlock layer' : 'Lock layer'"
              @click.stop="emit('toggle-layer-lock', overlay.id)"
            >
              <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8">
                <rect x="5" y="10" width="14" height="10" rx="2" />
                <path :d="overlay.locked ? 'M8 10V7a4 4 0 0 1 8 0v3' : 'M16 10V7a4 4 0 0 0-8 0'" />
              </svg>
            </button>
            <button
              class="image-layer-action"
              :title="overlay.visible ? 'Hide layer' : 'Show layer'"
              :aria-label="overlay.visible ? 'Hide layer' : 'Show layer'"
              @click.stop="emit('toggle-layer', overlay.id)"
            >
              <svg v-if="overlay.visible" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8">
                <path d="M2.5 12s3.5-6 9.5-6 9.5 6 9.5 6-3.5 6-9.5 6-9.5-6-9.5-6Z" />
                <circle cx="12" cy="12" r="2.5" />
              </svg>
              <svg v-else viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8">
                <path d="m3 3 18 18M10.6 6.1A9.5 9.5 0 0 1 12 6c6 0 9.5 6 9.5 6a15.3 15.3 0 0 1-2.2 2.8M6.1 6.1C3.8 7.8 2.5 12 2.5 12s3.5 6 9.5 6c1 0 1.9-.2 2.7-.4" />
              </svg>
            </button>
            <button
              class="image-layer-action remove"
              title="Remove layer"
              aria-label="Remove layer"
              @click.stop="emit('remove', overlay.id)"
            >
              <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8">
                <path d="M4 7h16M9 7V4h6v3M7 7l1 14h8l1-14M10 11v6M14 11v6" />
              </svg>
            </button>
          </div>
        </div>
        <div v-else class="image-set-empty">Add artwork here.</div>
      </section>
    </div>

    <div class="image-layer paint-layer-row">
      <div class="paint-layer-swatch" aria-hidden="true" />
      <span class="image-layer-name">{{ store.paintLayerName }}</span>
      
      <button
        class="image-layer-action"
        :class="{ active: store.paintLayerLocked }"
        :title="store.paintLayerLocked ? 'Unlock paint layer' : 'Lock paint layer'"
        :aria-label="store.paintLayerLocked ? 'Unlock paint layer' : 'Lock paint layer'"
        @click="emit('toggle-paint-lock')"
      >
        <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8">
          <rect x="5" y="10" width="14" height="10" rx="2" />
          <path :d="store.paintLayerLocked ? 'M8 10V7a4 4 0 0 1 8 0v3' : 'M16 10V7a4 4 0 0 0-8 0'" />
        </svg>
      </button>
      <button
        class="image-layer-action"
        :title="store.paintLayerVisible ? 'Hide paint layer' : 'Show paint layer'"
        :aria-label="store.paintLayerVisible ? 'Hide paint layer' : 'Show paint layer'"
        @click="emit('toggle-paint')"
      >
        <svg v-if="store.paintLayerVisible" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8">
          <path d="M2.5 12s3.5-6 9.5-6 9.5 6 9.5 6-3.5 6-9.5 6-9.5-6-9.5-6Z" />
          <circle cx="12" cy="12" r="2.5" />
        </svg>
        <svg v-else viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8">
          <path d="m3 3 18 18M10.6 6.1A9.5 9.5 0 0 1 12 6c6 0 9.5 6 9.5 6a15.3 15.3 0 0 1-2.2 2.8" />
        </svg>
      </button>
    </div>

    <fieldset v-if="active" class="image-controls" :disabled="active.locked">
      <div v-if="active.locked" class="palette-note warn">Layer locked.</div>
      <button v-if="active.kind === 'text'" class="btn assembly-action" @click="emit('edit-text', active.id)">Edit vector text</button>
      <div class="assembly-segmented">
        <button
          class="btn small" :class="{ active: active.mapping !== 'surface' }"
          @click="emit('make-planar')"
        >Planar</button>
        <button
          class="btn small" :class="{ active: active.mapping === 'surface' }"
          @click="emit('pin-surface')"
        >Surface wrap</button>
      </div>
      <label v-if="active.mapping === 'surface'" class="assembly-toggle">
        <input v-model="active.showDistortion" type="checkbox" @pointerdown="beginEdit" @change="endEdit('Toggle distortion heatmap')" />
        <span>Distortion heatmap · green good, red stretched</span>
      </label>
      <label v-if="active.mapping === 'surface'" class="assembly-toggle">
        <input v-model="active.surfacePreserveAspect" type="checkbox" @pointerdown="beginEdit" @change="endEdit('Toggle surface proportions')" />
        <span>Preserve image proportions</span>
      </label>
      <div v-if="active.mapping === 'surface'" class="palette-note">
        Drag the corner handles to fit the image to your model.
      </div>
      <label class="assembly-toggle">
        <input v-model="active.repeat" type="checkbox" @pointerdown="beginEdit" @change="endEdit()" />
        <span>Repeat image outside frame</span>
      </label>
      <label class="assembly-toggle">
        <input v-model="active.mirror" type="checkbox" @pointerdown="beginEdit" @change="endEdit()" />
        <span>Mirror onto back faces</span>
      </label>
      <label class="assembly-toggle">
        <input v-model="store.imageHandlesVisible" type="checkbox" />
        <span>Show canvas handles</span>
      </label>

      <label class="image-value-row">
        <span>Opacity</span>
        <input v-model.number="active.opacity" type="range" min="0" max="1" step="0.01" @pointerdown="beginEdit" @change="endEdit()" />
        <input v-model.number="active.opacity" class="image-number" type="number" min="0" max="1" step="0.01" @focus="beginEdit" @change="endEdit()" @blur="endEdit()" />
      </label>
      <label v-if="active.mapping !== 'surface'" class="image-value-row">
        <span>Scale</span>
        <input v-model.number="active.scale" type="range" min="0.1" max="4" step="0.05" @pointerdown="beginEdit" @change="endEdit()" />
        <input v-model.number="active.scale" class="image-number" type="number" min="0.1" max="8" step="0.05" @focus="beginEdit" @change="endEdit()" @blur="endEdit()" />
      </label>
      <label v-if="active.mapping !== 'surface'" class="image-value-row">
        <span>Rotation</span>
        <input v-model.number="active.rotationDeg" type="range" min="-180" max="180" step="1" @pointerdown="beginEdit" @change="endEdit()" />
        <input v-model.number="active.rotationDeg" class="image-number" type="number" step="1" @focus="beginEdit" @change="endEdit()" @blur="endEdit()" />
      </label>
      <label v-if="active.mapping !== 'surface'" class="image-value-row">
        <span>Horizontal</span>
        <input v-model.number="active.offsetX" type="range" min="-2" max="2" step="0.01" @pointerdown="beginEdit" @change="endEdit()" />
        <input v-model.number="active.offsetX" class="image-number" type="number" step="0.01" @focus="beginEdit" @change="endEdit()" @blur="endEdit()" />
      </label>
      <label v-if="active.mapping !== 'surface'" class="image-value-row">
        <span>Vertical</span>
        <input v-model.number="active.offsetY" type="range" min="-2" max="2" step="0.01" @pointerdown="beginEdit" @change="endEdit()" />
        <input v-model.number="active.offsetY" class="image-number" type="number" step="0.01" @focus="beginEdit" @change="endEdit()" @blur="endEdit()" />
      </label>
      <div class="image-control-actions">
        <button class="btn small" @click="resetTransform">Reset layer</button>
        <button class="btn small" @click="emit('reframe')">Fit from current view</button>
      </div>
    </fieldset>

    <div v-if="store.imageOverlays.length" class="palette-note">
      The main colors in your image are added as filaments. You can adjust them before exporting.
    </div>
    <div v-if="active" class="palette-note warn">
      <template v-if="store.layoutView === 'assembly'">
        Drag the image to move it. Use the corners to resize it and the top handle to rotate it across your parts.
      </template>
      <template v-else>
        Switch to Arrange to position artwork across your parts.
      </template>
    </div>
  </section>
</template>
