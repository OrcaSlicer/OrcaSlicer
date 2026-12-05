/** Shared Lucide icons (ISC; Feather-derived icons MIT). See ../LICENSE-LUCIDE. */
import { Search, Check, ChevronDown, ChevronUp, ChevronLeft, ChevronRight, Undo2, Redo2, Maximize,
  Download, Upload, X, Plus, Minus, Trash2, Copy, Link, Unlink, Command, CircleHelp, House,
  Printer, Move, Crosshair, Box, Eye, EyeOff, RotateCcw, SlidersHorizontal, Layers,
  MapPin, Navigation, SquareDashed, Circle, Square, Triangle, Type, Image, Settings,
  ArrowLeft, ArrowRight, Play, Bell, LayoutDashboard, ChartColumn, Activity, Menu,
  ZoomIn, ZoomOut, GripVertical, PanelLeft, PanelRight, FilePlus, FileUp, FolderOpen, Save,
  Lock, Unlock, Magnet, KeyRound, CircleAlert, Palette } from 'lucide'

const icons = { search:Search, check:Check, 'chevron-down':ChevronDown, 'chevron-up':ChevronUp,
  'chevron-left':ChevronLeft, 'chevron-right':ChevronRight, undo:Undo2, redo:Redo2, maximize:Maximize,
  download:Download, upload:Upload, x:X, plus:Plus, minus:Minus, trash:Trash2, copy:Copy, link:Link,
  unlink:Unlink, command:Command, help:CircleHelp, home:House, printer:Printer, move:Move,
  crosshair:Crosshair, box:Box, eye:Eye, 'eye-off':EyeOff, reset:RotateCcw, sliders:SlidersHorizontal,
  layers:Layers, 'map-pin':MapPin, navigation:Navigation, 'square-dashed':SquareDashed, circle:Circle,
  square:Square, triangle:Triangle, type:Type, image:Image, settings:Settings, 'arrow-left':ArrowLeft,
  'arrow-right':ArrowRight, play:Play, bell:Bell, dashboard:LayoutDashboard, chart:ChartColumn,
  activity:Activity, menu:Menu, 'zoom-in':ZoomIn, 'zoom-out':ZoomOut, grip:GripVertical,
  'panel-left':PanelLeft, 'panel-right':PanelRight, 'file-plus':FilePlus, 'file-up':FileUp,
  'folder-open':FolderOpen, save:Save, lock:Lock, unlock:Unlock, magnet:Magnet, key:KeyRound, alert:CircleAlert, palette:Palette }

// Icon names choose from this fixed map; arbitrary markup is never accepted.
const escape = value => String(value).replaceAll('&','&amp;').replaceAll('"','&quot;').replaceAll('<','&lt;')
export function iconMarkup(name) {
  const nodes = icons[name]
  if (!nodes) return ''
  const body = nodes.map(([tag,attrs]) => `<${tag} ${Object.entries(attrs).map(([key,value])=>`${key}="${escape(value)}"`).join(' ')}></${tag}>`).join('')
  return `<svg class="i" xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" width="18" height="18" fill="none" stroke="currentColor" stroke-width="1.75" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true" focusable="false">${body}</svg>`
}

export class StrataIcon extends (globalThis.HTMLElement ?? class {}) {
  static observedAttributes = ['name']
  connectedCallback() { this.setAttribute('aria-hidden','true'); this.render() }
  attributeChangedCallback() { if (this.isConnected) this.render() }
  render() { this.innerHTML = iconMarkup(this.getAttribute('name')) }
}
if (globalThis.customElements && !customElements.get('strata-icon')) customElements.define('strata-icon', StrataIcon)
