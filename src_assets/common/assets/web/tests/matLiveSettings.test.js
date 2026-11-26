import test from 'node:test'
import assert from 'node:assert/strict'
import { matSourceAdvice, normalizeAudioDevices } from '../utils/audioDevices.js'
import { useConfig } from '../composables/useConfig.js'
import { matLiveFailureStage, useMatLiveStatus } from '../composables/useMatLiveStatus.js'
import { resetBootstrapDataCache } from '../config/bootstrapData.js'

test('MAT persists one switch and normalizes saved checkbox values', async (t) => {
  const previousWindow = globalThis.window
  globalThis.window = { dispatchEvent() {} }
  t.after(() => { globalThis.window = previousWindow; resetBootstrapDataCache() })
  const posted = []
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    assert.equal(url, '/api/config')
    if (options.method === 'POST') {
      posted.push(JSON.parse(options.body))
      return new Response(JSON.stringify({ status: true }), { status: 200 })
    }
    return new Response(JSON.stringify({ platform: 'windows', mat_live: 'true' }), { status: 200 })
  })
  resetBootstrapDataCache()
  const state = useConfig()
  state.initTabs()
  await state.loadConfig()
  assert.equal(state.config.value.mat_live, 'enabled')
  assert.equal(state.config.value.mat_source, 'objects')
  state.config.value.mat_source = 'bed'
  assert.equal(await state.save(), true)
  assert.equal(posted[0].mat_live, 'enabled')
  assert.equal(posted[0].mat_source, 'bed')
  assert.equal('mat_live_pipe' in posted[0], false)
  assert.equal('mat_live_producer' in posted[0], false)
  state.config.value.mat_live = 'disabled'
  assert.equal(await state.save(), true)
  assert.equal('mat_live' in posted[1], false)
})

test('automatic status polling stops when hidden or unmounted', async (t) => {
  const previousDocument = globalThis.document
  globalThis.document = { hidden: false }
  t.after(() => { globalThis.document = previousDocument })
  let tick, cleared
  t.mock.method(globalThis, 'setInterval', (callback, delay) => { assert.equal(delay, 3000); tick = callback; return 42 })
  t.mock.method(globalThis, 'clearInterval', (timer) => { cleared = timer })
  const fetch = t.mock.method(globalThis, 'fetch', async () => new Response(JSON.stringify({ state: 'unobserved' }), { status: 200 }))
  const state = useMatLiveStatus()
  state.start()
  state.start()
  await new Promise((resolve) => setImmediate(resolve))
  assert.equal(fetch.mock.callCount(), 1)
  globalThis.document.hidden = true
  tick()
  assert.equal(fetch.mock.callCount(), 1)
  globalThis.document.hidden = false
  tick()
  await new Promise((resolve) => setImmediate(resolve))
  assert.equal(fetch.mock.callCount(), 2)
  state.dispose()
  assert.equal(cleared, 42)
  tick()
  assert.equal(fetch.mock.callCount(), 2)
})

test('status uses GET only, prevents overlap and clears stale readiness on errors', async (t) => {
  let finish
  const fetch = t.mock.method(globalThis, 'fetch', async (url, options) => {
    assert.equal(url, '/api/mat/status')
    assert.equal(options.method, undefined)
    assert.equal(options.body, undefined)
    assert.equal(options.cache, 'no-store')
    return await new Promise((resolve) => { finish = resolve })
  })
  const state = useMatLiveStatus()
  const pending = state.refresh()
  await state.refresh()
  assert.equal(fetch.mock.callCount(), 1)
  finish(new Response(JSON.stringify({ state: 'streaming', last_error: '' }), { status: 200 }))
  await pending
  assert.equal(state.status.value.state, 'streaming')
  const failed = state.refresh()
  finish(new Response('{}', { status: 503 }))
  await failed
  assert.equal(state.status.value.state, 'unavailable')
  const stale = state.refresh()
  state.dispose()
  finish(new Response(JSON.stringify({ state: 'streaming' }), { status: 200 }))
  await stale
  assert.equal(state.status.value.state, 'unavailable')
  await state.refresh()
  assert.equal(fetch.mock.callCount(), 3)
})

test('a status request timeout clears the previous connected state', async (t) => {
  const controller = new AbortController()
  t.mock.method(AbortSignal, 'timeout', (delay) => { assert.equal(delay, 2500); return controller.signal })
  t.mock.method(globalThis, 'fetch', async (_url, options) => await new Promise((resolve, reject) => {
    options.signal.addEventListener('abort', () => reject(new Error('Timed out')), { once: true })
  }))
  const state = useMatLiveStatus()
  state.status.value = { state: 'ready' }
  const pending = state.refresh()
  controller.abort()
  await pending
  assert.equal(state.status.value.state, 'unavailable')
  assert.equal(state.loading.value, false)
})

test('streaming details retain the confirmed endpoint and the first delivery failure', async (t) => {
  const response = {
    state: 'streaming', source: 'native', negotiated_codec: 'mat-live-v1',
    endpoint: '{confirmed-endpoint}', endpoint_confirmed: true,
    first_error: 'Source bytes stopped', first_error_stage: 'pipe_payload',
    last_error: 'Live MAT stopped', first_error_time_ms: 1234, error_count: 2,
    timings: { pipe_read: { samples: 250, max_us: 25000 } },
  }
  t.mock.method(globalThis, 'fetch', async () => new Response(JSON.stringify(response), { status: 200 }))
  const state = useMatLiveStatus()
  await state.refresh()
  assert.deepEqual(state.status.value, response)
  assert.equal(matLiveFailureStage(state.status.value), 'source_delivery')
  assert.equal(matLiveFailureStage({ first_error_stage: 'pipe_connect' }), 'pipe_connect')
  assert.equal(matLiveFailureStage({ first_error_stage: 'pipe_handshake' }), 'pipe_handshake')
  assert.equal(matLiveFailureStage({ first_error_stage: 'credit' }), 'send_queue')
  assert.equal(matLiveFailureStage({ first_error_stage: 'credit', recent_error_stage: 'pipe_owner' }, 'recent_error_stage'), 'source_process')
  assert.equal(matLiveFailureStage({ first_error_stage: 'pacing' }), 'send_schedule')
  assert.equal(matLiveFailureStage({ first_error_stage: 'send-queue' }), 'send_queue')
  assert.equal(matLiveFailureStage({ first_error_stage: 'pipe_restart' }), 'audio_recovery')
  assert.equal(matLiveFailureStage({ first_error_stage: 'unexpected-new-stage' }), 'unknown')
  state.dispose()
})

test('MAT advice uses the selected endpoint and confirmed capture, including stale device IDs', () => {
  const steam = { id: 'steam', state: 'active', virtual: 'steam_streaming', maxDynamicObjects: 128 }
  assert.equal(matSourceAdvice([steam], 'missing', null, 'objects', 'steam').device, steam)
  assert.equal(matSourceAdvice([steam], 'missing', null, 'native', 'steam').device, null)
  const headphones = { id: 'phones', state: 'active', name: 'Headphones' }
  assert.equal(matSourceAdvice([steam, headphones], '', null, 'objects', 'phones').device, headphones)
  const { render } = normalizeAudioDevices({ render: [
    { id: 'hdmi', name: 'Monitor', max_dynamic_objects: 20 },
    { id: 'steam', name: 'Steam', channels: 6, sample_rate: 48000, bed_compatible: true, max_dynamic_objects: 0 },
    { id: 'old', name: 'Old API', default: true },
  ] })
  const active = { source: 'native', source_state: 'ready', endpoint_confirmed: true, endpoint: 'hdmi' }
  assert.equal(matSourceAdvice(render, 'Monitor', active).mode, 'native')
  assert.equal(matSourceAdvice(render, 'retired endpoint', active).device.id, 'hdmi')
  assert.equal(matSourceAdvice(render, 'Steam', active).mode, 'bed')
  assert.equal(matSourceAdvice(render, 'hdmi', null).mode, 'objects')
  assert.equal(matSourceAdvice(render, 'hdmi', { ...active, source_state: 'error' }).mode, 'objects')
  assert.equal(matSourceAdvice(render, '', null).mode, 'unknown')
  assert.equal(matSourceAdvice(render, 'missing', null).mode, 'unknown')
  assert.equal(matSourceAdvice([{ ...render[0], nativeMat: true }], 'hdmi', null).mode, 'native')
  assert.equal(matSourceAdvice([{ ...render[1], bedCompatible: false }], 'steam', null).mode, 'unknown')
})
