/**
 * Preview of prep commands with the environment variables Sunshine sets for a stream.
 *
 * Sunshine passes `SUNSHINE_APP_*` and `SUNSHINE_CLIENT_*` variables to prep commands.
 * Commands use them as `${NAME}` or `$NAME` in POSIX shells and as `%NAME%` in Windows
 * `cmd`. The preview substitutes example values, so users can check a command such as a
 * resolution change before they start a stream.
 */

/**
 * Example values for a 1080p, 60 FPS stereo client without HDR.
 */
export const SAMPLE_STREAM = Object.freeze({
  SUNSHINE_APP_ID: '1',
  SUNSHINE_APP_NAME: 'Desktop',
  SUNSHINE_CLIENT_NAME: 'Moonlight',
  SUNSHINE_CLIENT_WIDTH: '1920',
  SUNSHINE_CLIENT_HEIGHT: '1080',
  SUNSHINE_CLIENT_FPS: '60',
  SUNSHINE_CLIENT_HDR: 'false',
  SUNSHINE_CLIENT_GCMAP: '0',
  SUNSHINE_CLIENT_HOST_AUDIO: 'false',
  SUNSHINE_CLIENT_ENABLE_SOPS: 'true',
  SUNSHINE_CLIENT_AUDIO_CONFIGURATION: '2.0',
})

/**
 * Matches `${SUNSHINE_X}`, `$SUNSHINE_X` and `%SUNSHINE_X%`.
 */
const VARIABLE_PATTERN = /\$\{(SUNSHINE_[A-Z0-9_]+)\}|\$(SUNSHINE_[A-Z0-9_]+)|%(SUNSHINE_[A-Z0-9_]+)%/g

/**
 * Check whether a command uses Sunshine stream variables.
 *
 * @param {string} command Prep command.
 * @returns {boolean} True if the command references at least one variable.
 */
export function usesStreamVariables(command) {
  return typeof command === 'string' && new RegExp(VARIABLE_PATTERN.source).test(command)
}

/**
 * Replace Sunshine stream variables with example values.
 *
 * Unknown variables are kept as written, so typos stay visible in the preview.
 *
 * @param {string} command Prep command.
 * @param {Record<string, string>} values Variable values.
 * @returns {string} The command with known variables replaced.
 */
export function expandStreamVariables(command, values = SAMPLE_STREAM) {
  if (typeof command !== 'string') {
    return ''
  }
  return command.replace(VARIABLE_PATTERN, (match, braced, bare, percent) => {
    const name = braced || bare || percent
    return Object.hasOwn(values, name) ? values[name] : match
  })
}

/**
 * Preview a prep command for the app being edited.
 *
 * @param {string} command Prep command.
 * @param {string} appName Name of the app being edited, used for `SUNSHINE_APP_NAME`.
 * @returns {string} The expanded command, or an empty string if it uses no variables.
 */
export function previewPrepCommand(command, appName) {
  if (!usesStreamVariables(command)) {
    return ''
  }
  const values = appName ? { ...SAMPLE_STREAM, SUNSHINE_APP_NAME: appName } : SAMPLE_STREAM
  return expandStreamVariables(command, values)
}
