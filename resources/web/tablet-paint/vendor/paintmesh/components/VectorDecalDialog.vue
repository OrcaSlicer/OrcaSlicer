<script setup lang="ts">
import { reactive } from 'vue'
import { DEFAULT_VECTOR_TEXT_STYLE } from '../core/image/vector.ts'
import type { VectorTextStyle } from '../store.ts'

const props = defineProps<{ initial?: VectorTextStyle; baseColor: string }>()
const emit = defineEmits<{ (e: 'apply', style: VectorTextStyle): void; (e: 'close'): void }>()
const style = reactive<VectorTextStyle>({ ...DEFAULT_VECTOR_TEXT_STYLE, ...props.initial })
</script>

<template>
  <div class="scene-import-backdrop" @mousedown.self="$emit('close')">
    <form role="dialog" aria-modal="true" aria-label="Add text to your model" class="scene-import-dialog vector-dialog" v-modal="() => $emit('close')" @submit.prevent="emit('apply', { ...style })">
      <h2>Add text to your model</h2>
      <label class="mesh-reduce-field"><span>Text</span><input v-model="style.text" required autofocus /></label>
      <div class="export-custom-grid">
        <label><span>Font</span><select v-model="style.fontFamily"><option>sans-serif</option><option>serif</option><option>monospace</option></select></label>
        <label><span>Fill</span><input v-model="style.fillColor" type="color" /></label>
        <label><span>Outline</span><input v-model="style.strokeColor" type="color" /></label>
      </div>
      <label class="image-value-row"><span>Outline width</span><input v-model.number="style.strokeWidth" type="range" min="0" max="12" step="0.5" /><input v-model.number="style.strokeWidth" type="number" aria-label="Outline width" min="0" max="12" step="0.5" /></label>
      <label class="assembly-toggle"><input v-model="style.curved" type="checkbox" /><span>Curved text</span></label>
      <label v-if="style.curved" class="image-value-row"><span>Curve</span><input v-model.number="style.curve" type="range" min="-100" max="100" step="1" /><span>{{ style.curve }}</span></label>
      <label class="assembly-toggle"><input v-model="style.knockout" type="checkbox" /><span>Cut out text using filament 1</span><i class="filament-swatch" :style="{ background: props.baseColor }" aria-hidden="true" /></label>
      <label class="mesh-reduce-field"><span>Surface effect</span><select v-model="style.effect"><option value="flat">Flat color</option><option value="emboss">Emboss marker</option><option value="deboss">Deboss marker</option></select></label>
      <label v-if="style.effect !== 'flat'" class="image-value-row"><span>Depth</span><input v-model.number="style.effectDepthMm" type="range" min="0.2" max="3" step="0.1" /><span>{{ style.effectDepthMm }}mm</span></label>
      <p class="mesh-reduce-note">Save a project to keep this text editable. The printed text uses filament colors; raised and recessed effects are guides and do not change the shape.</p>
      <div class="mesh-reduce-actions"><button type="button" class="btn" @click="$emit('close')">Cancel</button><button class="btn primary">{{ initial ? 'Update text' : 'Add text' }}</button></div>
    </form>
  </div>
</template>
