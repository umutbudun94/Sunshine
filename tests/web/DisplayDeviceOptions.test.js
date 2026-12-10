import { mount } from '@vue/test-utils'
import { describe, expect, it } from 'vitest'

import configTabs from '../../src_assets/common/assets/web/configs/config_tabs.json'
import DisplayDeviceOptions from '../../src_assets/common/assets/web/configs/tabs/audiovideo/DisplayDeviceOptions.vue'

function mountOptions(platform, overrides = {}) {
  const config = {
    ...structuredClone(configTabs.find(tab => tab.id === 'av').options),
    dd_configuration_option: 'verify_only',
    ...overrides,
  }
  const wrapper = mount(DisplayDeviceOptions, {
    props: { platform, config },
    global: {
      mocks: { $t: key => key },
      stubs: { Checkbox: true, Trash2: true },
    },
  })
  return { wrapper, config }
}

describe('display device options', () => {
  it('offers the Linux display tool and only the options Linux supports', async () => {
    const { wrapper, config } = mountOptions('linux')

    expect(config.dd_linux_backend).toBe('auto')
    const backend = wrapper.get('#dd_linux_backend')
    expect(backend.findAll('option').map(option => option.attributes('value')))
      .toEqual(['auto', 'xrandr', 'wlr-randr', 'kscreen-doctor'])
    expect(backend.findAll('option')[0].text()).toBe('config.dd_linux_backend_auto')
    expect(wrapper.get('label[for="dd_linux_backend"]')).toBeDefined()

    await backend.setValue('wlr-randr')
    expect(config.dd_linux_backend).toBe('wlr-randr')

    expect(wrapper.get('#dd_configuration_option').findAll('option').map(option => option.attributes('value')))
      .toEqual(['disabled', 'verify_only'])
    expect(wrapper.find('#dd_hdr_option').exists()).toBe(false)
    expect(wrapper.find('#dd_wa_hdr_toggle_delay').exists()).toBe(false)
    expect(wrapper.find('#dd_resolution_option').exists()).toBe(true)
    expect(wrapper.find('#dd_refresh_rate_option').exists()).toBe(true)
    expect(wrapper.find('#dd_config_revert_delay').exists()).toBe(true)
    wrapper.unmount()
  })

  it('keeps a Windows-only value selected on Linux instead of showing a blank field', () => {
    const { wrapper } = mountOptions('linux', { dd_configuration_option: 'ensure_primary' })
    const select = wrapper.get('#dd_configuration_option')
    expect(select.findAll('option').map(option => option.attributes('value')))
      .toEqual(['disabled', 'verify_only', 'ensure_primary'])
    expect(select.element.value).toBe('ensure_primary')
    wrapper.unmount()
  })

  it('hides the Linux display tool while display configuration is disabled', () => {
    const { wrapper } = mountOptions('linux', { dd_configuration_option: 'disabled' })
    expect(wrapper.find('#dd_configuration_option').exists()).toBe(true)
    expect(wrapper.find('#dd_linux_backend').exists()).toBe(false)
    expect(wrapper.find('#dd_resolution_option').exists()).toBe(false)
    wrapper.unmount()
  })

  it('keeps the full Windows options without the Linux display tool', () => {
    const { wrapper } = mountOptions('windows')
    expect(wrapper.find('#dd_linux_backend').exists()).toBe(false)
    expect(wrapper.find('#dd_hdr_option').exists()).toBe(true)
    expect(wrapper.get('#dd_configuration_option').findAll('option').map(option => option.attributes('value')))
      .toEqual(['disabled', 'verify_only', 'ensure_active', 'ensure_primary', 'ensure_only_display'])
    wrapper.unmount()
  })

  it.each(['macos', 'freebsd'])('renders nothing on %s', platform => {
    const { wrapper } = mountOptions(platform)
    expect(wrapper.find('#dd_configuration_option').exists()).toBe(false)
    wrapper.unmount()
  })
})
