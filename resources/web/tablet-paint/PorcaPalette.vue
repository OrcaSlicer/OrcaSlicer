<script setup lang="ts">
import { store } from './vendor/paintmesh/store.ts'
</script>
<template>
  <section class="porca-palette" aria-label="Choose a filament">
    <h2>Paint with</h2>
    <div class="porca-filaments">
      <button v-for="(filament, i) in store.palette" :key="i" class="porca-filament" :aria-label="`Filament ${i + 1}`" :aria-pressed="store.activeSlot === i + 1" :style="{'--filament-color': filament.color}" @click="store.activeSlot = i + 1; store.mode = 'paint'">
        <span class="porca-swatch" aria-hidden="true" /><span>{{ i + 1 }}</span>
      </button>
    </div>
  </section>
</template>
