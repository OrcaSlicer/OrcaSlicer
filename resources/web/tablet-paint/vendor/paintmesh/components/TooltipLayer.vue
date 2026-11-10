<script setup lang="ts">
import { nextTick, onBeforeUnmount, onMounted, ref } from 'vue'

type Placement = 'top' | 'right' | 'bottom' | 'left'

const tooltip = ref<HTMLDivElement | null>(null)
const visible = ref(false)
const text = ref('')
const left = ref(0)
const top = ref(0)
const placement = ref<Placement>('bottom')

let target: HTMLElement | null = null
let showTimer: number | null = null
let hideTimer: number | null = null
let touchActiveUntil = 0
let focusTooltipBlockedUntil = 0

const TARGET_SELECTOR = '[data-tooltip]:not([data-tooltip-disabled]), [title]:not([data-tooltip-disabled]), button[aria-label]:not([data-tooltip-disabled]), [role="button"][aria-label]:not([data-tooltip-disabled])'
const HOVER_DELAY_MS = 420
const TOUCH_LINGER_MS = 1600
const GAP = 10
const EDGE = 8

function clearTimers(): void {
  if (showTimer !== null) window.clearTimeout(showTimer)
  if (hideTimer !== null) window.clearTimeout(hideTimer)
  showTimer = null
  hideTimer = null
}

function findTarget(event: Event): HTMLElement | null {
  const element = event.target instanceof Element ? event.target : null
  return element?.closest<HTMLElement>(TARGET_SELECTOR) ?? null
}

/** Move native title text into our tooltip so browser tooltip never doubles it. */
function tooltipText(element: HTMLElement): string {
  const nativeTitle = element.getAttribute('title')?.trim()
  if (nativeTitle) {
    element.dataset.tooltip = nativeTitle
    if (!element.getAttribute('aria-label')) element.setAttribute('aria-label', nativeTitle)
    element.removeAttribute('title')
    return nativeTitle
  }
  return element.dataset.tooltip?.trim() || element.getAttribute('aria-label')?.trim() || ''
}

async function positionTooltip(element: HTMLElement): Promise<void> {
  await nextTick()
  if (!visible.value || target !== element || !tooltip.value || !element.isConnected) return

  const anchor = element.getBoundingClientRect()
  const bubble = tooltip.value.getBoundingClientRect()
  const viewportWidth = window.innerWidth
  const viewportHeight = window.innerHeight
  let nextPlacement: Placement
  let x: number
  let y: number

  // Side rails read better horizontally; normal controls prefer below/above.
  if (anchor.left < 76 && anchor.right + GAP + bubble.width <= viewportWidth - EDGE) {
    nextPlacement = 'right'
    x = anchor.right + GAP
    y = anchor.top + (anchor.height - bubble.height) / 2
  } else if (
    anchor.right > viewportWidth - 76 &&
    anchor.left - GAP - bubble.width >= EDGE
  ) {
    nextPlacement = 'left'
    x = anchor.left - GAP - bubble.width
    y = anchor.top + (anchor.height - bubble.height) / 2
  } else if (anchor.bottom + GAP + bubble.height <= viewportHeight - EDGE) {
    nextPlacement = 'bottom'
    x = anchor.left + (anchor.width - bubble.width) / 2
    y = anchor.bottom + GAP
  } else {
    nextPlacement = 'top'
    x = anchor.left + (anchor.width - bubble.width) / 2
    y = anchor.top - GAP - bubble.height
  }

  placement.value = nextPlacement
  left.value = Math.round(Math.min(Math.max(x, EDGE), viewportWidth - bubble.width - EDGE))
  top.value = Math.round(Math.min(Math.max(y, EDGE), viewportHeight - bubble.height - EDGE))
}

function show(element: HTMLElement, delay = 0): void {
  clearTimers()
  const nextText = tooltipText(element)
  if (!nextText) return
  target = element

  const reveal = (): void => {
    showTimer = null
    if (target !== element || !element.isConnected) return
    text.value = nextText
    visible.value = true
    void positionTooltip(element)
  }

  if (delay > 0) showTimer = window.setTimeout(reveal, delay)
  else reveal()
}

function hide(delay = 0): void {
  if (showTimer !== null) window.clearTimeout(showTimer)
  showTimer = null
  if (hideTimer !== null) window.clearTimeout(hideTimer)
  const dismiss = (): void => {
    hideTimer = null
    visible.value = false
    target = null
  }
  if (delay > 0) hideTimer = window.setTimeout(dismiss, delay)
  else dismiss()
}

function onPointerOver(event: PointerEvent): void {
  if (event.pointerType === 'touch') return
  const element = findTarget(event)
  if (!element || element === target) return
  show(element, HOVER_DELAY_MS)
}

function onPointerOut(event: PointerEvent): void {
  if (event.pointerType === 'touch') return
  if (!target) return
  const related = event.relatedTarget instanceof Node ? event.relatedTarget : null
  if (related && target.contains(related)) return
  hide()
}

function onPointerDown(event: PointerEvent): void {
  focusTooltipBlockedUntil = performance.now() + 500
  if (event.pointerType !== 'touch' && event.pointerType !== 'pen') {
    hide()
    return
  }
  const element = findTarget(event)
  if (!element) return
  touchActiveUntil = performance.now() + TOUCH_LINGER_MS
  show(element, HOVER_DELAY_MS)
}

function onPointerUp(event: PointerEvent): void {
  if (event.pointerType !== 'touch' && event.pointerType !== 'pen') return
  hide(250)
}

function onFocusIn(event: FocusEvent): void {
  if (performance.now() < Math.max(touchActiveUntil, focusTooltipBlockedUntil)) return
  const element = findTarget(event)
  if (element) show(element, 120)
}

function onFocusOut(event: FocusEvent): void {
  if (!target) return
  const related = event.relatedTarget instanceof Node ? event.relatedTarget : null
  if (related && target.contains(related)) return
  hide()
}

function onViewportChange(): void {
  hide()
}

onMounted(() => {
  document.addEventListener('pointerover', onPointerOver, true)
  document.addEventListener('pointerout', onPointerOut, true)
  document.addEventListener('pointerdown', onPointerDown, true)
  document.addEventListener('pointerup', onPointerUp, true)
  document.addEventListener('pointercancel', onViewportChange, true)
  document.addEventListener('focusin', onFocusIn, true)
  document.addEventListener('focusout', onFocusOut, true)
  window.addEventListener('scroll', onViewportChange, true)
  window.addEventListener('resize', onViewportChange)
})

onBeforeUnmount(() => {
  clearTimers()
  document.removeEventListener('pointerover', onPointerOver, true)
  document.removeEventListener('pointerout', onPointerOut, true)
  document.removeEventListener('pointerdown', onPointerDown, true)
  document.removeEventListener('pointerup', onPointerUp, true)
  document.removeEventListener('pointercancel', onViewportChange, true)
  document.removeEventListener('focusin', onFocusIn, true)
  document.removeEventListener('focusout', onFocusOut, true)
  window.removeEventListener('scroll', onViewportChange, true)
  window.removeEventListener('resize', onViewportChange)
})
</script>

<template>
  <Teleport to="body">
    <Transition name="tooltip-fade">
      <div
        v-if="visible"
        ref="tooltip"
        class="app-tooltip"
        :data-placement="placement"
        :style="{ left: `${left}px`, top: `${top}px` }"
        role="tooltip"
      >
        {{ text }}
      </div>
    </Transition>
  </Teleport>
</template>
