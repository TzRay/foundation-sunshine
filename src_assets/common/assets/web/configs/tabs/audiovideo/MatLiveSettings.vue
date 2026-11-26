<script setup>
import { computed, onBeforeUnmount, onMounted } from 'vue'
import { MFooter, MGroup, MSection } from 'foundation-ui/vue'
import CfgSwitch from '../../../components/cfg/CfgSwitch.vue'
import { matLiveFailureStage, useMatLiveStatus } from '../../../composables/useMatLiveStatus.js'
import CfgChoice from '../../../components/cfg/CfgChoice.vue'
import { useI18n } from 'vue-i18n'
import { matSourceAdvice } from '../../../utils/audioDevices.js'

const props = defineProps(['config', 'platform', 'devices'])
const { t } = useI18n()
const sources = computed(() => ['objects', 'bed', 'native'].map(value => ({ value, label: t('config.mat_source_' + value) })))
const sendTimeouts = [60, 70, 80, 100, 120].map(value => ({ value, label: `${value} ms` }))
const { status, loading, start, dispose } = useMatLiveStatus()
const advice = computed(() => matSourceAdvice(props.devices.failed.value ? [] : props.devices.render.value,
  props.config.audio_sink, status.value, props.config.mat_source, props.config.virtual_sink))
const bedLayout = computed(() => ({ 2: '2.0', 6: '5.1', 8: '7.1' })[advice.value.device?.channels])
const adviceKey = computed(() => advice.value.mode === 'bed' && bedLayout.value === '2.0' ? 'stereo' : advice.value.mode)
const knownStates = new Set(['disabled', 'audio_disabled', 'unobserved', 'ready', 'streaming', 'idle', 'error', 'unsupported', 'starting', 'waiting_host', 'stopped'])
const state = computed(() => knownStates.has(status.value?.state) ? status.value.state : 'unavailable')
const source = computed(() => status.value?.active_input)
const failureStage = computed(() => matLiveFailureStage(status.value))
onMounted(start)
onBeforeUnmount(dispose)
</script>

<template>
  <MSection>
    <MGroup>
      <CfgSwitch :config="config" k="mat_live" def="disabled" />
      <CfgChoice :disabled="config.mat_live !== 'enabled'" :config="config" k="mat_source" def="objects"
        :options="sources" />
      <CfgChoice :disabled="config.mat_live !== 'enabled'" :config="config" k="mat_send_timeout_ms" :def="80"
        :options="sendTimeouts" />
    </MGroup>
    <MFooter v-if="config.mat_live === 'enabled' && platform === 'windows'">
      <span v-if="advice.device" class="mat-detail">{{ t('config.mat_device', { name: advice.device.name }) }}</span>
      <span v-if="advice.device?.channels" class="mat-detail">{{ t('config.mat_mix', { count: advice.device.channels, hz: advice.device.sampleRate }) }}</span>
      <span v-if="advice.device?.maxDynamicObjects === 0" class="mat-detail">{{ t('config.mat_no_objects') }}</span>
      <span class="mat-detail">{{ t('config.mat_advice_' + adviceKey, { layout: bedLayout, count: advice.device?.maxDynamicObjects }) }}</span>
      <span class="mat-detail">{{ t('config.mat_route_hint') }}</span>
      <span v-if="config.mat_source === 'objects' && status?.object_endpoint_identity === false" class="mat-detail">{{ t('config.mat_objects_unbound') }}</span>
      <span v-if="status?.objects_observed" class="mat-detail">{{ t('config.mat_objects_verified') }}</span>
    </MFooter>
    <MFooter v-if="config.mat_live === 'enabled' && config.mat_source === 'native'">{{ $t('config.mat_source_native_desc') }}</MFooter>
    <MFooter role="status" aria-live="polite">
      {{ $t('config.mat_live_status') }}: {{ $t(loading && !status ? 'config.mat_live_loading' : `config.mat_live_state_${state}`) }}

      <span v-if="status?.configured_source" class="mat-detail">{{ $t('config.mat_applied_mode') }}: {{ $t('config.mat_source_' + status.configured_source) }}</span>
      <span v-if="source" class="mat-detail">{{ $t('config.mat_live_capture_source') }}: {{ $t('config.mat_source_' + source) }}</span>
      <span v-if="status?.endpoint_confirmed && status?.endpoint" class="mat-detail">{{ $t('config.mat_live_endpoint') }}: {{ advice.confirmed?.name || status.endpoint }}</span>
      <span v-if="status?.negotiated_codec === 'mat-live-v1'" class="mat-detail">{{ $t('config.mat_live_codec') }}: MAT</span>
      <span v-if="status?.negotiated_codec === 'mat-live-v1'" class="mat-detail">{{ $t('config.mat_live_output_boundary') }}</span>
      <span v-if="status?.first_error" class="mat-detail">
        {{ $t('config.mat_live_first_error') }} ({{ $t('config.mat_live_stage_' + failureStage) }}): {{ status.first_error }}
      </span>
      <span v-if="status?.recent_error && (status.recent_error !== status.first_error || status.recent_error_stage !== status.first_error_stage)" class="mat-detail">
        {{ $t('config.mat_recent_error') }} ({{ $t('config.mat_live_stage_' + matLiveFailureStage(status, 'recent_error_stage')) }}): {{ status.recent_error }}
      </span>
      <span v-if="status?.last_error && ![status.first_error, status.recent_error].includes(status.last_error)" class="mat-detail">
        <template v-if="status.last_error === status.source_error">{{ $t('config.mat_live_stage_source_process') }} · </template>{{ status.last_error }}
      </span>
    </MFooter>
  </MSection>
</template>

<style scoped>
.mat-detail { display: block; overflow-wrap: anywhere; }
</style>
