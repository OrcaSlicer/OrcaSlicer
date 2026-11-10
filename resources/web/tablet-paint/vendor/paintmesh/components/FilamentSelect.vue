<script setup lang="ts">
import { computed, nextTick, onBeforeUnmount, onMounted, ref } from 'vue'
import { store } from '../store.ts'

const props = defineProps<{
  modelValue: number
  ariaLabel: string
}>()

const emit = defineEmits<{
  (e: 'update:modelValue', value: number): void
}>()

const root = ref<HTMLElement | null>(null)
const trigger = ref<HTMLButtonElement | null>(null)
const menu = ref<HTMLElement | null>(null)
const open = ref(false)
const menuStyle = ref<Record<string, string>>({})
const selected = computed(() => store.palette[props.modelValue - 1])

function positionMenu(): void {
  const rect = trigger.value?.getBoundingClientRect()
  if (!rect) return
  const width = Math.max(230, rect.width)
  const estimatedHeight = Math.min(288, store.palette.length * 44 + 12)
  const left = Math.max(8, Math.min(rect.left, window.innerWidth - width - 8))
  const roomBelow = window.innerHeight - rect.bottom - 8
  const top = roomBelow >= Math.min(estimatedHeight, 180)
    ? rect.bottom + 5
    : Math.max(8, rect.top - estimatedHeight - 5)
  menuStyle.value = {
    top: `${top}px`,
    left: `${left}px`,
    width: `${width}px`,
    maxHeight: `${Math.min(288, window.innerHeight - top - 8)}px`,
  }
}

async function setOpen(value: boolean): Promise<void> {
  open.value = value
  if (!value) return
  await nextTick()
  positionMenu()
}

function choose(slot: number): void {
  emit('update:modelValue', slot)
  open.value = false
  void nextTick(() => trigger.value?.focus())
}

function onDocumentPointerDown(event: PointerEvent): void {
  if (!open.value) return
  const target = event.target as Node | null
  if (target && (root.value?.contains(target) || menu.value?.contains(target))) return
  open.value = false
}

function onDocumentKeyDown(event: KeyboardEvent): void {
  if (!open.value || event.key !== 'Escape') return
  event.preventDefault()
  open.value = false
  trigger.value?.focus()
}

function onViewportChange(): void {
  if (open.value) positionMenu()
}

onMounted(() => {
  document.addEventListener('pointerdown', onDocumentPointerDown, true)
  document.addEventListener('keydown', onDocumentKeyDown)
  window.addEventListener('resize', onViewportChange)
  window.addEventListener('scroll', onViewportChange, true)
})

onBeforeUnmount(() => {
  document.removeEventListener('pointerdown', onDocumentPointerDown, true)
  document.removeEventListener('keydown', onDocumentKeyDown)
  window.removeEventListener('resize', onViewportChange)
  window.removeEventListener('scroll', onViewportChange, true)
})
</script>

<template>
  <span ref="root" class="filament-select">
    <button
      ref="trigger"
      type="button"
      class="filament-select-trigger"
      :aria-label="ariaLabel"
      data-tooltip-disabled
      aria-haspopup="listbox"
      :aria-expanded="open"
      @click="setOpen(!open)"
      @keydown.arrow-down.prevent="setOpen(true)"
    >
      <i class="filament-swatch" :style="{ background: selected?.color }" />
      <span>{{ modelValue }} · {{ selected?.label ?? 'Filament' }}</span>
      <svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.7" aria-hidden="true">
        <path d="m4 6 4 4 4-4" />
      </svg>
    </button>

    <Teleport to="body">
      <div
        v-if="open"
        ref="menu"
        class="filament-select-menu"
        :style="menuStyle"
        role="listbox"
        :aria-label="ariaLabel"
      >
        <button
          v-for="(slot, index) in store.palette"
          :key="index"
          type="button"
          class="filament-select-option"
          :class="{ selected: modelValue === index + 1 }"
          role="option"
          :aria-selected="modelValue === index + 1"
          @click="choose(index + 1)"
        >
          <i class="filament-swatch" :style="{ background: slot.color }" />
          <span><strong>Filament {{ index + 1 }}</strong><small>{{ slot.label }} · {{ slot.color.toUpperCase() }}</small></span>
          <svg v-if="modelValue === index + 1" viewBox="0 0 20 20" fill="none" stroke="currentColor" stroke-width="2" aria-hidden="true">
            <path d="m4 10 4 4 8-8" />
          </svg>
        </button>
      </div>
    </Teleport>
  </span>
</template>
