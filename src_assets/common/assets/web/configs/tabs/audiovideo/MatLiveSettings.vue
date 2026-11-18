<script setup>
import { computed, onBeforeUnmount, onMounted } from 'vue'
import { MFooter, MGroup, MSection } from 'foundation-ui/vue'
import CfgSwitch from '../../../components/cfg/CfgSwitch.vue'
import { matLiveFailureStage, useMatLiveStatus } from '../../../composables/useMatLiveStatus.js'
import CfgChoice from '../../../components/cfg/CfgChoice.vue'
import { useI18n } from 'vue-i18n'

defineProps(['config'])
const { t } = useI18n()
const sources = computed(() => ['objects', 'bed', 'native'].map(value => ({ value, label: t('config.mat_source_' + value) })))
const { status, loading, start, dispose } = useMatLiveStatus()
const knownStates = new Set(['disabled', 'audio_disabled', 'unobserved', 'ready', 'streaming', 'idle', 'error', 'unsupported', 'starting', 'waiting_host', 'stopped'])
const state = computed(() => knownStates.has(status.value?.state) ? status.value.state : 'unavailable')
const source = computed(() => ['bed', 'native', 'objects'].includes(status.value?.source) ? status.value.source : '')
const failureStage = computed(() => matLiveFailureStage(status.value))
onMounted(start)
onBeforeUnmount(dispose)
</script>

<template>
  <MSection>
    <MGroup>
      <CfgSwitch :config="config" k="mat_live" def="disabled" />
      <CfgChoice v-if="config.mat_live === 'enabled'" :config="config" k="mat_source" def="objects"
        :options="sources" />
    </MGroup>
    <MFooter v-if="config.mat_live === 'enabled' && config.mat_source === 'native'">{{ $t('config.mat_source_native_desc') }}</MFooter>
    <MFooter role="status" aria-live="polite">
      {{ $t('config.mat_live_status') }}: {{ $t(loading && !status ? 'config.mat_live_loading' : `config.mat_live_state_${state}`) }}

      <span v-if="source" class="mat-detail">{{ $t('config.mat_live_capture_source') }}: {{ $t('config.mat_source_' + source) }}</span>
      <span v-if="status?.endpoint_confirmed && status?.endpoint" class="mat-detail">{{ $t('config.mat_live_endpoint') }}: {{ status.endpoint }}</span>
      <span v-if="status?.negotiated_codec === 'mat-live-v1'" class="mat-detail">{{ $t('config.mat_live_codec') }}: MAT</span>
      <span v-if="status?.negotiated_codec === 'mat-live-v1'" class="mat-detail">{{ $t('config.mat_live_output_boundary') }}</span>
      <span v-if="status?.first_error" class="mat-detail">
        {{ $t('config.mat_live_first_error') }} ({{ $t('config.mat_live_stage_' + failureStage) }}): {{ status.first_error }}
      </span>
      <span v-else-if="status?.last_error" class="mat-detail">{{ status.last_error }}</span>
    </MFooter>
  </MSection>
</template>

<style scoped>
.mat-detail { display: block; overflow-wrap: anywhere; }
</style>
