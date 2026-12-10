import { describe, expect, it, vi } from 'vitest'

vi.mock('../../src_assets/common/assets/web/Navbar.vue', () => ({
  default: { template: '<div />' },
}))

import Config from '../../src_assets/common/assets/web/Config.vue'
import {
  BACKUP_FORMAT,
  BackupError,
  backupFileName,
  createBackup,
  downloadJson,
  parseBackup,
} from '../../src_assets/common/assets/web/config_backup'

const NOW = new Date('2026-12-10T12:34:56Z')

function backupText(config, extra = {}) {
  return JSON.stringify({ ...createBackup(config, '2026.1210.0', NOW), ...extra })
}

function expectReason(fn, reason) {
  try {
    fn()
  } catch (error) {
    expect(error).toBeInstanceOf(BackupError)
    expect(error.reason).toBe(reason)
    return
  }
  throw new Error('expected a BackupError')
}

describe('configuration backup files', () => {
  it('creates a dated, self-describing backup that does not share state with the form', () => {
    const config = { sunshine_name: 'Living room', dd_mode_remapping: { mixed: [] } }
    const backup = createBackup(config, '2026.1210.0', NOW)
    expect(backup).toEqual({
      format: BACKUP_FORMAT,
      format_version: 1,
      sunshine_version: '2026.1210.0',
      created: '2026-12-10T12:34:56.000Z',
      config,
    })
    config.dd_mode_remapping.mixed.push({})
    expect(backup.config.dd_mode_remapping.mixed).toEqual([])
    expect(createBackup({}, '', NOW).sunshine_version).toBe('unknown')
    expect(backupFileName(NOW)).toBe('sunshine-config-2026-12-10.json')
  })

  it('reads known settings and reports the ones this version does not know', () => {
    const result = parseBackup(backupText({ port: 47999, dd_linux_backend: 'xrandr', removed_option: 'x' }), ['port', 'dd_linux_backend'])
    expect(result.config).toEqual({ port: 47999, dd_linux_backend: 'xrandr' })
    expect(result.skippedKeys).toEqual(['removed_option'])
    expect(result.sunshineVersion).toBe('2026.1210.0')
    expect(parseBackup(backupText({ port: 1 }, { sunshine_version: undefined }), ['port']).sunshineVersion).toBe('unknown')
  })

  it('rejects files that are not usable backups', () => {
    expectReason(() => parseBackup('{not json', ['port']), 'config.backup_error_json')
    expectReason(() => parseBackup('null', ['port']), 'config.backup_error_format')
    expectReason(() => parseBackup('{"port": 1}', ['port']), 'config.backup_error_format')
    expectReason(() => parseBackup(backupText({ port: 1 }, { format_version: 2 }), ['port']), 'config.backup_error_version')
    expectReason(() => parseBackup(backupText({ port: 1 }, { format_version: '1' }), ['port']), 'config.backup_error_version')
    expectReason(() => parseBackup(backupText({ port: 1 }, { format_version: 0 }), ['port']), 'config.backup_error_version')
    expectReason(() => parseBackup(backupText({ port: 1 }, { config: [] }), ['port']), 'config.backup_error_empty')
    expectReason(() => parseBackup(backupText({ port: 1 }, { config: null }), ['port']), 'config.backup_error_empty')
    expectReason(() => parseBackup(backupText({ unknown: 1 }), ['port']), 'config.backup_error_empty')
  })

  it('skips settings whose kind does not match the form', () => {
    const current = { port: '47989', global_prep_cmd: [], dd_mode_remapping: { mixed: [] } }
    const known = Object.keys(current)
    const { config, skippedKeys } = parseBackup(backupText({ port: 48000, global_prep_cmd: 'oops', dd_mode_remapping: null }), known, current)
    expect(config).toEqual({ port: 48000 })
    expect(skippedKeys).toEqual(['global_prep_cmd', 'dd_mode_remapping'])
    expect(parseBackup(backupText({ global_prep_cmd: [{ do: 'a' }] }), known, current).config).toEqual({ global_prep_cmd: [{ do: 'a' }] })
  })

  it('downloads the backup through a temporary link', async () => {
    const url = { createObjectURL: vi.fn(() => 'blob:backup'), revokeObjectURL: vi.fn() }
    const click = vi.spyOn(HTMLAnchorElement.prototype, 'click').mockImplementation(() => {})
    vi.useFakeTimers()
    downloadJson('backup.json', { port: 1 }, document, url)

    expect(click).toHaveBeenCalledTimes(1)
    const blob = url.createObjectURL.mock.calls[0][0]
    expect(blob.type).toBe('application/json')
    expect(JSON.parse(await blob.text())).toEqual({ port: 1 })
    expect(url.revokeObjectURL).not.toHaveBeenCalled()
    vi.runAllTimers()
    expect(url.revokeObjectURL).toHaveBeenCalledWith('blob:backup')
    expect(document.querySelector('a')).toBeNull()
    vi.useRealTimers()
    click.mockRestore()
  })
})

describe('configuration page backup actions', () => {
  function fileEvent(text) {
    const input = { files: text === null ? [] : [{ text: () => Promise.resolve(text) }], value: 'C:\\fakepath\\backup.json' }
    return { target: input }
  }

  function pageContext(config) {
    return {
      config,
      saved: true,
      restarted: true,
      backupMessage: 'old',
      backupError: 'old',
      backupSkipped: ['old'],
      knownConfigKeys: () => new Set(['port', 'sunshine_name']),
    }
  }

  it('fills the form from a backup without saving it', async () => {
    const context = pageContext({ port: 47989, sunshine_name: 'Old' })
    const event = fileEvent(backupText({ port: 48000, extra: true }))
    await Config.methods.importConfig.call(context, event)

    expect(context.config).toEqual({ port: 48000, sunshine_name: 'Old' })
    expect(context.saved).toBe(false)
    expect(context.restarted).toBe(false)
    expect(context.backupMessage).toBe('config.backup_imported')
    expect(context.backupError).toBe('')
    expect(context.backupSkipped).toEqual(['extra'])
    expect(event.target.value).toBe('')
  })

  it('shows why a file was rejected and keeps the form unchanged', async () => {
    const context = pageContext({ port: 47989 })
    await Config.methods.importConfig.call(context, fileEvent('{"format": "other"}'))
    expect(context.config).toEqual({ port: 47989 })
    expect(context.backupError).toBe('config.backup_error_format')
    expect(context.backupMessage).toBe('')

    const failing = pageContext({ port: 47989 })
    const event = { target: { files: [{ text: () => Promise.reject(new Error('read failed')) }], value: 'x' } }
    await Config.methods.importConfig.call(failing, event)
    expect(failing.backupError).toBe('config.backup_error_json')
    expect(event.target.value).toBe('')
  })

  it('ignores an empty file selection', async () => {
    const context = pageContext({ port: 47989 })
    await Config.methods.importConfig.call(context, fileEvent(null))
    expect(context.backupMessage).toBe('old')
  })

  it('knows the keys from the settings tabs and the loaded configuration', () => {
    const keys = Config.methods.knownConfigKeys.call({ config: { custom_key: 1 } })
    expect(keys.has('custom_key')).toBe(true)
    expect(keys.has('dd_linux_backend')).toBe(true)
    expect(Config.methods.knownConfigKeys.call({ config: null }).has('port')).toBe(true)
  })

  it('exports the form including unsaved edits', () => {
    const click = vi.spyOn(HTMLAnchorElement.prototype, 'click').mockImplementation(() => {})
    // jsdom does not implement object URLs, so provide them before spying.
    URL.createObjectURL ??= () => ''
    URL.revokeObjectURL ??= () => {}
    const createObjectURL = vi.spyOn(URL, 'createObjectURL').mockReturnValue('blob:x')
    const revokeObjectURL = vi.spyOn(URL, 'revokeObjectURL').mockImplementation(() => {})
    const context = { version: '1.0', serialize: () => ({ port: 1 }) }
    vi.useFakeTimers()
    Config.methods.exportConfig.call(context)
    vi.runAllTimers()
    vi.useRealTimers()
    expect(click).toHaveBeenCalledTimes(1)
    expect(createObjectURL).toHaveBeenCalledTimes(1)
    expect(revokeObjectURL).toHaveBeenCalledWith('blob:x')
    vi.restoreAllMocks()
  })
})
