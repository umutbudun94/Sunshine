import { describe, expect, it, vi } from 'vitest'

vi.mock('../../src_assets/common/assets/web/Navbar.vue', () => ({
  default: { template: '<div />' },
}))

import Apps from '../../src_assets/common/assets/web/Apps.vue'
import {
  SAMPLE_STREAM,
  expandStreamVariables,
  previewPrepCommand,
  usesStreamVariables,
} from '../../src_assets/common/assets/web/prep_preview'

describe('prep command preview', () => {
  it('expands POSIX shell, braced and Windows cmd variables', () => {
    expect(expandStreamVariables('sh -c "xrandr --output HDMI-1 --mode ${SUNSHINE_CLIENT_WIDTH}x${SUNSHINE_CLIENT_HEIGHT} --rate $SUNSHINE_CLIENT_FPS"'))
      .toBe('sh -c "xrandr --output HDMI-1 --mode 1920x1080 --rate 60"')
    expect(expandStreamVariables('QRes.exe /X:%SUNSHINE_CLIENT_WIDTH% /Y:%SUNSHINE_CLIENT_HEIGHT% /R:%SUNSHINE_CLIENT_FPS%'))
      .toBe('QRes.exe /X:1920 /Y:1080 /R:60')
    expect(expandStreamVariables('hdr=${SUNSHINE_CLIENT_HDR} audio=$SUNSHINE_CLIENT_AUDIO_CONFIGURATION'))
      .toBe('hdr=false audio=2.0')
  })

  it('keeps unknown variables and other text as written', () => {
    expect(expandStreamVariables('echo ${SUNSHINE_CLIENT_WIDHT} $HOME %PATH%')).toBe('echo ${SUNSHINE_CLIENT_WIDHT} $HOME %PATH%')
    expect(expandStreamVariables('echo ${SUNSHINE_CLIENT_WIDTH}', { SUNSHINE_CLIENT_WIDTH: '2560' })).toBe('echo 2560')
    expect(expandStreamVariables(undefined)).toBe('')
  })

  it('detects whether a command uses stream variables', () => {
    expect(usesStreamVariables('kscreen-doctor output.1.mode.${SUNSHINE_CLIENT_WIDTH}x${SUNSHINE_CLIENT_HEIGHT}')).toBe(true)
    expect(usesStreamVariables('%SUNSHINE_APP_NAME%')).toBe(true)
    expect(usesStreamVariables('xrandr --output HDMI-1 --mode 3840x2160')).toBe(false)
    expect(usesStreamVariables('')).toBe(false)
    expect(usesStreamVariables(null)).toBe(false)
    // The check must not keep regex state between calls.
    expect(usesStreamVariables('$SUNSHINE_CLIENT_FPS')).toBe(true)
    expect(usesStreamVariables('$SUNSHINE_CLIENT_FPS')).toBe(true)
  })

  it('previews only commands that use variables and uses the edited app name', () => {
    expect(previewPrepCommand('notify-send "$SUNSHINE_APP_NAME"', 'Steam Big Picture')).toBe('notify-send "Steam Big Picture"')
    expect(previewPrepCommand('notify-send "$SUNSHINE_APP_NAME"', '')).toBe(`notify-send "${SAMPLE_STREAM.SUNSHINE_APP_NAME}"`)
    expect(previewPrepCommand('systemctl --user stop syncthing', 'Steam')).toBe('')
  })

  it('exposes the preview to the app editor', () => {
    const context = { editForm: { name: 'Desktop 4K' } }
    expect(Apps.methods.prepPreview.call(context, 'echo %SUNSHINE_APP_NAME% ${SUNSHINE_CLIENT_FPS}')).toBe('echo Desktop 4K 60')
    expect(Apps.methods.prepPreview.call({}, 'echo ${SUNSHINE_CLIENT_FPS}')).toBe('echo 60')
    expect(Apps.methods.prepPreview.call(context, 'echo hi')).toBe('')
  })
})
