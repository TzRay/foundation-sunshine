// SPDX-License-Identifier: GPL-3.0-only
// The settings data of this product: the search index of its settings and the text of its interface languages, generated from the tab templates and
// the locale files (scripts/gen-config-index.mjs). foundation-ui carries none of it; importing this module hands it over (provideSettingsData), so
// the shared list pane, the search, the recent list and the pins speak this product's words. Import it before anything draws.
import { provideSettingsData } from 'foundation-ui/settings/provider.js'
import { SETTING_META as sharedMeta, isChanged as sharedIsChanged } from 'foundation-ui/settings/meta.js'
import { homesOf as sharedHomesOf } from 'foundation-ui/settings/displayTree.js'
import { SEARCH_INDEX } from './searchIndex.js'
import { LABELS } from './labels.js'
import { ALIASES } from './aliases.js'

provideSettingsData({ searchIndex: SEARCH_INDEX, labels: LABELS, aliases: ALIASES })

export { SEARCH_INDEX, LABELS, ALIASES }

// The source selector lives alongside the MAT switch in this fork.
export const SETTING_META = Object.freeze({ ...sharedMeta, mat_source: { tier: 3, control: 'seg', def: 'objects' } })
export const homesOf = (key) => sharedHomesOf(key === 'mat_source' ? 'mat_live' : key)
export const homeOf = (key) => homesOf(key)[0] || null
export function isChanged(key, value) {
  if (key === 'mat_source') return !!value && value !== SETTING_META.mat_source.def
  return sharedIsChanged(key, value)
}
