<script setup lang="ts">
import { session } from './porca-runtime.ts'
import { store } from './vendor/paintmesh/store.ts'
import logo from '../../branding/porca-wordmark.svg'
defineProps<{ controlsOpen: boolean }>()
defineEmits<{(e: 'controls'): void; (e: 'apply'): void; (e: 'save'): void; (e: 'open'): void}>()
</script>
<template>
  <header class="porca-toolbar">
    <img :src="logo" alt="Porca" width="92" height="30" />
    <span class="porca-model-name">{{ store.fileName || 'Paint on iPad' }}</span>
    <div class="porca-toolbar-actions">
      <button class="btn porca-controls-toggle" :aria-expanded="controlsOpen" aria-controls="painting-controls" @click="$emit('controls')">Colors &amp; artwork</button>
      <details class="porca-draft-menu">
        <summary class="btn">Save painting</summary>
        <div>
          <button class="btn" :disabled="store.busy" @click="$emit('save')">Download draft</button>
          <button class="btn" :disabled="store.busy || session.state !== 'ready'" @click="$emit('open')">Open draft</button>
        </div>
      </details>
      <button class="btn primary porca-apply" :disabled="store.busy || !['ready', 'disconnected'].includes(session.state)" @click="$emit('apply')">
        {{ session.state === 'applied' ? 'Applied' : session.state === 'sending' ? 'Applying…' : session.state === 'disconnected' ? 'Retry Apply' : 'Apply to Porca' }}
      </button>
    </div>
  </header>
  <p class="porca-session-status" :class="{ 'session-error': ['rejected', 'disconnected'].includes(session.state) }" role="status">{{ session.message }}</p>
</template>
