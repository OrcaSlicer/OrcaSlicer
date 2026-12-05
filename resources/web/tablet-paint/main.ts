import { createApp, markRaw } from 'vue'
import App from './vendor/paintmesh/App.vue'
import { modal } from './vendor/paintmesh/platform/modal.ts'
import { PorcaPaintBridge } from './porca-session.js'
import { session } from './porca-runtime.ts'
import './vendor/strata-shell/icons.js'
import './vendor/tokens/carbon.css'
import './vendor/tokens/paper.css'
import './vendor/tokens/spacing.css'
import './vendor/paintmesh/style.css'
import './porca.css'

try {
  const scene = await session.connection.scene()
  document.documentElement.dataset.orcaTheme = scene.theme === 'dark' ? 'dark' : 'light'
  session.bridge = markRaw(new PorcaPaintBridge(scene))
  session.state = 'ready'
  session.message = 'Pencil paints. One finger turns the model. Two fingers move and zoom.'
  createApp(App).directive('modal', modal).mount('#app')
} catch (error) {
  const panel = document.getElementById('app')!
  panel.className = 'porca-start-error'
  const title = document.createElement('h1')
  title.textContent = 'Your model couldn’t open'
  const message = document.createElement('p')
  message.textContent = error instanceof Error ? error.message : 'Check your Wi-Fi and open the link from Porca again.'
  const retry = document.createElement('button')
  retry.className = 'btn primary'
  retry.textContent = 'Try again'
  retry.addEventListener('click', () => location.reload())
  panel.replaceChildren(title, message, retry)
}
