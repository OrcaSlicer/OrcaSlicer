import type { Directive } from 'vue'

const cleanup = new WeakMap<HTMLElement, () => void>()
/** Keep keyboard focus in the active dialog and restore it to its opener. */
export const modal: Directive<HTMLElement, () => void> = {
  mounted(element, binding) {
    const opener = document.activeElement instanceof HTMLElement ? document.activeElement : null
    const blocked: { element: HTMLElement; inert: boolean }[] = []
    let current: HTMLElement = element
    while (current.parentElement) {
      for (const sibling of current.parentElement.children) {
        if (sibling !== current && sibling instanceof HTMLElement) {
          blocked.push({ element: sibling, inert: sibling.inert })
          sibling.inert = true
        }
      }
      current = current.parentElement
      if (current === document.body) break
    }
    function fields(): HTMLElement[] {
      return Array.from(element.querySelectorAll<HTMLElement>('button:not(:disabled), a[href], input:not(:disabled), select:not(:disabled), textarea:not(:disabled), [tabindex="0"]'))
        .filter(field => field.getClientRects().length > 0)
    }
    function keydown(event: KeyboardEvent): void {
      if (event.key === 'Escape') {
        event.preventDefault()
        event.stopImmediatePropagation()
        binding.value?.()
      } else if (event.key === 'Tab') {
        const available = fields()
        const first = available[0], last = available.at(-1)
        if (!first || !last) { event.preventDefault(); return }
        if (event.shiftKey && (document.activeElement === first || !element.contains(document.activeElement))) {
          event.preventDefault(); last.focus()
        } else if (!event.shiftKey && (document.activeElement === last || !element.contains(document.activeElement))) {
          event.preventDefault(); first.focus()
        }
      }
    }
    window.addEventListener('keydown', keydown, true)
    queueMicrotask(() => {
      if (!element.contains(document.activeElement)) fields()[0]?.focus()
    })
    cleanup.set(element, () => {
      window.removeEventListener('keydown', keydown, true)
      for (const sibling of blocked) sibling.element.inert = sibling.inert
      if (opener?.isConnected) opener.focus()
    })
  },
  unmounted(element) { cleanup.get(element)?.(); cleanup.delete(element) },
}
