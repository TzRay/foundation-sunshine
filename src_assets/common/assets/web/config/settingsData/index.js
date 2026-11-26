// SPDX-License-Identifier: GPL-3.0-only
// The settings data of this product: the search index of its settings and the text of its interface languages, generated from the tab templates and
// the locale files (scripts/gen-config-index.mjs). foundation-ui carries none of it; importing this module hands it over (provideSettingsData), so
// the shared list pane, the search, the recent list and the pins speak this product's words. Import it before anything draws.
import { provideSettingsData } from 'foundation-ui/settings/provider.js'
import { SETTING_META as sharedMeta, isChanged as sharedIsChanged } from 'foundation-ui/settings/meta.js'
import { homesOf as sharedHomesOf } from 'foundation-ui/settings/displayTree.js'
import { parseSettingsHash as sharedParseSettingsHash } from 'foundation-ui/settings/index.js'
import { SEARCH_INDEX } from './searchIndex.js'
import { LABELS } from './labels.js'
import { ALIASES } from './aliases.js'

provideSettingsData({ searchIndex: SEARCH_INDEX, labels: LABELS, aliases: ALIASES })

export { SEARCH_INDEX, LABELS, ALIASES }

// MAT belongs to Audio output in this fork. The shared display tree still lists the switch under Advanced.
const matKeys = ['mat_live', 'mat_source', 'mat_send_timeout_ms']
export const homesOf = (key) => matKeys.includes(key) ? [] : sharedHomesOf(key)
export const homeOf = (key) => homesOf(key)[0] || null
const matMeta = {
  mat_source: { tier: 3, control: 'seg', def: 'objects' },
  mat_send_timeout_ms: { tier: 3, control: 'sheet', def: 80 },
}
export const SETTING_META = Object.freeze({ ...sharedMeta, ...matMeta })

export function resolveSettingPlace(place) {
  if (place?.tab === 'display' && matKeys.includes(place.focus)) {
    return SEARCH_INDEX.find(({ id }) => id === place.focus).params
  }
  return place
}

export const parseSettingsHash = (hash) => resolveSettingPlace(sharedParseSettingsHash(hash, SEARCH_INDEX))

export function isChanged(key, value) {
  if (Object.hasOwn(matMeta, key)) return !!value && String(value) !== String(matMeta[key].def)
  return sharedIsChanged(key, value)
}
