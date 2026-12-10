/**
 * Export and import of the Sunshine configuration as a JSON backup file.
 *
 * An export contains the configuration shown in the web UI, including unsaved edits.
 * An import only fills the form: the user reviews it and saves it as usual, so a wrong
 * file never reaches the server without confirmation. Keys that the current Sunshine
 * version does not know are skipped and reported.
 */

/**
 * Marker that identifies a Sunshine configuration backup.
 */
export const BACKUP_FORMAT = 'sunshine-config-backup'

/**
 * Version of the backup file layout.
 */
export const BACKUP_FORMAT_VERSION = 1

/**
 * Build a backup object.
 *
 * @param {object} config Configuration as shown in the web UI.
 * @param {string} sunshineVersion Version of the running Sunshine.
 * @param {Date} now Time of the export.
 * @returns {object} Backup that can be written as JSON.
 */
export function createBackup(config, sunshineVersion, now = new Date()) {
  return {
    format: BACKUP_FORMAT,
    format_version: BACKUP_FORMAT_VERSION,
    sunshine_version: sunshineVersion || 'unknown',
    created: now.toISOString(),
    config: structuredClone(config),
  }
}

/**
 * File name for a backup made at the given time.
 *
 * @param {Date} now Time of the export.
 * @returns {string} File name such as `sunshine-config-2026-12-10.json`.
 */
export function backupFileName(now = new Date()) {
  return `sunshine-config-${now.toISOString().slice(0, 10)}.json`
}

/**
 * Error raised for a file that is not a usable backup.
 */
export class BackupError extends Error {
  /**
   * @param {string} reason Localization key that describes the problem.
   */
  constructor(reason) {
    super(reason)
    this.name = 'BackupError'
    this.reason = reason
  }
}

/**
 * Kind of a configuration value; text, numbers and booleans count as one kind because the form mixes them.
 *
 * @param {*} value Value to classify.
 * @returns {string} 'list', 'object', 'empty' or 'scalar'.
 */
function valueKind(value) {
  if (Array.isArray(value)) {
    return 'list'
  }
  if (value === null || value === undefined) {
    return 'empty'
  }
  return typeof value === 'object' ? 'object' : 'scalar'
}

/**
 * Read a backup file.
 *
 * @param {string} text File content.
 * @param {Iterable<string>} knownKeys Configuration keys of the running Sunshine.
 * @param {object} current Current form values. A value whose kind (text or number, list, object) differs
 *   from the current value of the same key is skipped, so a damaged file cannot break the form.
 * @returns {{config: object, skippedKeys: string[], sunshineVersion: string}} Known settings,
 *   the keys that were skipped, and the version that made the backup.
 * @throws {BackupError} If the file is not JSON, not a backup, from a newer format, or has no settings.
 */
export function parseBackup(text, knownKeys, current = {}) {
  let data
  try {
    data = JSON.parse(text)
  } catch {
    throw new BackupError('config.backup_error_json')
  }
  if (!data || typeof data !== 'object' || data.format !== BACKUP_FORMAT) {
    throw new BackupError('config.backup_error_format')
  }
  if (!Number.isInteger(data.format_version) || data.format_version > BACKUP_FORMAT_VERSION || data.format_version < 1) {
    throw new BackupError('config.backup_error_version')
  }
  if (!data.config || typeof data.config !== 'object' || Array.isArray(data.config)) {
    throw new BackupError('config.backup_error_empty')
  }

  const known = new Set(knownKeys)
  const config = {}
  const skippedKeys = []
  for (const [key, value] of Object.entries(data.config)) {
    const hasCurrent = current && Object.hasOwn(current, key)
    if (known.has(key) && (!hasCurrent || valueKind(value) === valueKind(current[key]))) {
      config[key] = value
    } else {
      skippedKeys.push(key)
    }
  }
  if (Object.keys(config).length === 0) {
    throw new BackupError('config.backup_error_empty')
  }
  return { config, skippedKeys, sunshineVersion: String(data.sunshine_version || 'unknown') }
}

/**
 * Offer a JSON object as a file download in the browser.
 *
 * @param {string} fileName Name of the downloaded file.
 * @param {object} data Object to write.
 * @param {Document} doc Document that hosts the temporary link.
 * @param {typeof URL} url URL implementation that creates object URLs.
 */
export function downloadJson(fileName, data, doc = document, url = URL) {
  const blob = new Blob([JSON.stringify(data, null, 2) + '\n'], { type: 'application/json' })
  const href = url.createObjectURL(blob)
  const link = doc.createElement('a')
  link.href = href
  link.download = fileName
  doc.body.appendChild(link)
  link.click()
  link.remove()
  // Some browsers (Safari) start the download asynchronously, so keep the URL alive briefly.
  setTimeout(() => url.revokeObjectURL(href), 1000)
}
