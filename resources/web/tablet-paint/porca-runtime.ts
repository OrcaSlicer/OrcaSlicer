import { reactive } from 'vue'
import { PorcaConnection, PorcaPaintBridge } from './porca-session.js'
export const session = reactive({
  bridge: null as PorcaPaintBridge | null,
  connection: new PorcaConnection(),
  state: 'loading' as 'loading' | 'ready' | 'sending' | 'disconnected' | 'applied' | 'rejected',
  message: 'Opening your model…',
})
