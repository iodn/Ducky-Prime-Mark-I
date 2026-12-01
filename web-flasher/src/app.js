import {
  FLASH_BASE,
  detectFormat,
  formatAddress,
  formatBytes,
  parseFirmware,
} from './hex.js?v=20261201.3';
import {
  AtmelDfu,
  DFU_STATE,
  DFU_STATUS,
  stateName,
  statusName,
} from './atmel-dfu.js?v=20261201.3';
import {
  getAuthorizedDuckies,
  isSecureContextForUsb,
  isWebUsbAvailable,
  openDucky,
  requestDuckyDevice,
} from './usb.js?v=20261201.3';

const $ = (id) => document.getElementById(id);

const els = {
  topStatus: $('top-status'),
  topLed: $('top-led'),
  topStatusText: $('top-status-text'),
  envAlert: $('env-alert'),
  envTitle: $('env-title'),
  envText: $('env-text'),
  result: $('result'),
  resultIcon: $('result-icon'),
  resultTitle: $('result-title'),
  resultText: $('result-text'),
  resultReset: $('result-reset'),
  resultDismiss: $('result-dismiss'),
  liveStatus: $('live-status'),

  devicePanel: document.querySelector('.device-panel'),
  devicePill: $('device-pill'),
  deviceLed: $('device-led'),
  devicePillText: $('device-pill-text'),
  deviceName: $('device-name'),
  deviceSub: $('device-sub'),
  factUsb: $('fact-usb'),
  factSerial: $('fact-serial'),
  factInterface: $('fact-interface'),
  factBootloader: $('fact-bootloader'),
  factFamily: $('fact-family'),
  factState: $('fact-state'),
  connectBtn: $('connect-btn'),
  disconnectBtn: $('disconnect-btn'),
  refreshBtn: $('refresh-btn'),
  resetBtn: $('reset-btn'),

  dropZone: $('drop-zone'),
  fileInput: $('file-input'),
  fileCard: $('file-card'),
  fileBadge: $('file-badge'),
  fileName: $('file-name'),
  fileMeta: $('file-meta'),
  fileHash: $('file-hash'),
  copyHashBtn: $('copy-hash-btn'),
  fileRange: $('file-range'),
  fileSize: $('file-size'),
  fileRecords: $('file-records'),
  fileIgnored: $('file-ignored'),
  fileStart: $('file-start'),
  fileWarnings: $('file-warnings'),
  removeFileBtn: $('remove-file-btn'),
  binBaseRow: $('bin-base-row'),
  binBase: $('bin-base'),
  formatPill: $('format-pill'),

  verifyToggle: $('verify-toggle'),
  flashBtn: $('flash-btn'),
  flashBtnLabel: $('flash-btn-label'),
  flashHint: $('flash-hint'),
  progress: $('progress'),
  progressStage: $('progress-stage'),
  progressPercent: $('progress-percent'),
  progressBar: $('progress-bar'),
  progressFill: $('progress-fill'),
  progressBytes: $('progress-bytes'),
  progressTime: $('progress-time'),
  progressWarning: $('progress-warning'),

  log: $('log'),
  logEmpty: $('log-empty'),
  verboseToggle: $('verbose-toggle'),
  clearLogBtn: $('clear-log-btn'),

  confirmDialog: $('confirm-dialog'),
  confirmLede: $('confirm-lede'),
  confirmWarning: $('confirm-warning'),
  confirmDevice: $('confirm-device'),
  confirmFile: $('confirm-file'),
  confirmRange: $('confirm-range'),
  confirmHash: $('confirm-hash'),
  confirmCheck: $('confirm-check'),
  confirmCancel: $('confirm-cancel'),
  confirmFlash: $('confirm-flash'),
  successDialog: $('success-dialog'),
  successClose: $('success-close'),
};

const state = {
  envOk: false,
  connected: false,
  busy: false,
  flashing: false,
  loading: false,
  loadGeneration: 0,
  device: null,
  transport: null,
  dfu: null,
  deviceLabel: '',
  deviceSerial: '',
  interfaceNumber: null,
  interfaceProtocol: null,
  deviceInfo: null,
  authorizedCount: 0,
  firmware: null,
  firmwareError: null,
  rawBytes: null,
  rawName: '',
  fileFormat: null,
  fileHash: '',
  fileBytes: 0,
  verified: false,
  wrote: false,
  flashComplete: false,
  stage: '',
  verbose: false,
  timer: null,
  startedAt: 0,
};

const STAGES = {
  erase: { label: 'Erasing application flash', base: 0, span: 6 },
  blank: { label: 'Blank-checking flash', base: 6, span: 9 },
  program: { label: 'Writing firmware', base: 15, span: 55 },
  verify: { label: 'Verifying flash', base: 70, span: 27 },
  start: { label: 'Starting application', base: 97, span: 3 },
};

const MAX_LOG_LINES = 600;
const MAX_FILE_BYTES = 4 * 1024 * 1024;

function clamp(value, min, max) {
  return Math.min(max, Math.max(min, value));
}

function shortHash(hash) {
  if (!hash) return 'Not available';
  if (hash.length <= 28) return hash;
  return `${hash.slice(0, 16)}…${hash.slice(-8)}`;
}

function formatCount(value) {
  return Number.isFinite(value) ? value.toLocaleString('en-US') : 'Not available';
}

function formatDuration(ms) {
  const totalSeconds = Math.max(0, ms) / 1000;
  if (totalSeconds < 60) return `${totalSeconds.toFixed(1)} s`;
  const minutes = Math.floor(totalSeconds / 60);
  const seconds = Math.floor(totalSeconds % 60);
  return `${minutes}m ${String(seconds).padStart(2, '0')}s`;
}

function log(level, message, detail) {
  if (level === 'debug' && !state.verbose) return;
  const li = document.createElement('li');
  li.className = `log-line level-${level}`;

  const time = document.createElement('span');
  time.className = 'log-time';
  time.textContent = new Date().toLocaleTimeString([], {
    hour12: false,
    hour: '2-digit',
    minute: '2-digit',
    second: '2-digit',
  });

  const levelEl = document.createElement('span');
  levelEl.className = 'log-level';
  levelEl.textContent = level;

  const messageEl = document.createElement('span');
  messageEl.className = 'log-msg';
  let text = String(message ?? '');
  const separator = /[.!?]$/.test(text) ? ' ' : ': ';
  if (detail instanceof Error) {
    if (detail.message && !text.includes(detail.message)) text += `${separator}${detail.message}`;
  } else if (typeof detail === 'string' && detail) {
    text += `${separator}${detail}`;
  }
  messageEl.textContent = text;

  li.append(time, levelEl, messageEl);

  const nearBottom = els.log.scrollHeight - els.log.scrollTop - els.log.clientHeight < 70;
  els.log.append(li);
  while (els.log.children.length > MAX_LOG_LINES) els.log.firstElementChild?.remove();
  els.logEmpty.hidden = true;
  if (nearBottom) els.log.scrollTop = els.log.scrollHeight;
}

function announce(text) {
  if (!els.liveStatus) return;
  els.liveStatus.textContent = String(text ?? '');
}

function setProgress(percent) {
  const value = clamp(percent, 0, 100);
  els.progressFill.style.transform = `scaleX(${(value / 100).toFixed(4)})`;
  els.progressBar.setAttribute('aria-valuenow', String(Math.round(value)));
  els.progressPercent.textContent = `${Math.round(value)}%`;
}

function setStage(stage, done = 0, total = 1) {
  const config = STAGES[stage];
  if (!config) return;
  const changed = state.stage !== stage;
  state.stage = stage;
  if (changed) announce(config.label);
  const fraction = total > 0 ? clamp(done / total, 0, 1) : 0;
  els.progressStage.textContent = config.label;
  els.progressBytes.textContent =
    total > 1 ? `${formatBytes(done)} / ${formatBytes(total)}` : done >= total ? 'Done' : 'Waiting';
  setProgress(config.base + config.span * fraction);
}

function startTimer() {
  stopTimer();
  state.startedAt = performance.now();
  els.progressTime.textContent = '0.0 s';
  state.timer = setInterval(() => {
    els.progressTime.textContent = formatDuration(performance.now() - state.startedAt);
  }, 200);
}

function stopTimer() {
  if (state.timer != null) {
    clearInterval(state.timer);
    state.timer = null;
  }
}

function resetProgress() {
  els.progress.hidden = true;
  els.progressStage.textContent = 'Preparing';
  els.progressBytes.textContent = 'Waiting';
  els.progressTime.textContent = '0.0 s';
  els.progressWarning.hidden = true;
  setProgress(0);
}

function setTopStatus(kind, text) {
  els.topLed.className = `led${kind ? ` is-${kind}` : ''}`;
  els.topStatusText.textContent = text;
}

function setDevicePill(kind, text) {
  els.deviceLed.className = `led${kind ? ` is-${kind}` : ''}`;
  els.devicePill.className = `status-pill${kind ? ` is-${kind}` : ''}`;
  els.devicePillText.textContent = text;
}

function updateTopStatus() {
  if (state.busy || state.flashing || state.loading) {
    setTopStatus('busy', 'Working');
  } else if (state.connected) {
    setTopStatus('live', 'DFU connected');
  } else if (state.authorizedCount > 0) {
    setTopStatus('', 'Paired device');
  } else {
    setTopStatus('', 'No device');
  }

  if (state.busy || state.flashing) {
    setDevicePill('busy', 'Working');
  } else if (state.connected) {
    setDevicePill('live', 'Connected');
  } else {
    setDevicePill('', 'Waiting');
  }
}

function showResult(kind, title, text, { reset = false } = {}) {
  els.result.className = `result is-${kind}`;
  els.result.hidden = false;
  els.resultIcon.textContent = kind === 'success' ? '✓' : kind === 'error' ? '!' : 'i';
  els.resultTitle.textContent = title;
  els.resultText.textContent = text;
  els.resultReset.hidden = !reset;
  const spokenTitle = /[.!?]$/.test(title) ? title : `${title}.`;
  announce(`${spokenTitle} ${text}`);
  const reduceMotion = window.matchMedia?.('(prefers-reduced-motion: reduce)').matches;
  requestAnimationFrame(() => {
    els.result.scrollIntoView({ behavior: reduceMotion ? 'auto' : 'smooth', block: 'nearest' });
  });
}

function hideResult() {
  els.result.hidden = true;
}

function friendlyDeviceError(error) {
  switch (error?.code) {
    case 'USB_OPEN':
      return 'The browser could not open the Ducky. Close dfu-programmer, QMK Toolbox, FLIP or any other USB tool, then reconnect the Ducky in DFU mode.';
    case 'USB_CLAIM':
      return 'The DFU interface is claimed by another program. Close it, unplug the Ducky, and reconnect in DFU mode.';
    case 'NO_DFU_INTERFACE':
      return 'The selected device does not expose a recognizable DFU interface. Reconnect it in DFU mode, hard-reload this page, and try again.';
    case 'WRONG_DEVICE':
      return 'That is not the Ducky DFU bootloader. Unplug it, hold the Ducky button, and plug it back in.';
    case 'USB_ALREADY_OPEN':
      return 'The Ducky is already open in another tab or application. Close it there and reconnect.';
    case 'WEBUSB_UNAVAILABLE':
      return 'WebUSB is not available. Open this page in Chrome or Edge over HTTPS or localhost.';
    default:
      return error?.message || 'The USB operation failed.';
  }
}

function friendlyFlashError(error) {
  switch (error?.code) {
    case 'VERIFY_MISMATCH':
      return `${error.message} The Ducky is still in DFU mode and was not started. Retry the flash; if it repeats, use a known-good image.`;
    case 'NOT_BLANK':
      return `${error.message} The erase did not complete. Reconnect the Ducky in DFU mode and retry.`;
    case 'USB_STALL':
    case 'DNLOAD_STALL':
    case 'UPLOAD_STALL':
    case 'STATUS_STALL':
      return 'The bootloader rejected a command. Unplug the Ducky, reconnect it in DFU mode, and retry.';
    case 'IDLE_TIMEOUT':
    case 'OPERATION_TIMEOUT':
    case 'DFU_TIMEOUT':
      return 'The bootloader stopped responding. Unplug the Ducky, reconnect it in DFU mode, and retry.';
    case 'NOT_IN_DFU':
      return 'The connected device is not in DFU mode. Unplug it, hold the button, and plug it back in.';
    case 'MANIFESTING':
      return error.message;
    case 'START_NOT_ACKNOWLEDGED':
      return error.message;
    default:
      if (AtmelDfu.isDisconnectError(error)) {
        return 'The Ducky disconnected during the operation. It should still be recoverable: reconnect it in DFU mode and retry.';
      }
      return error?.message || 'The flash operation failed.';
  }
}

function updateFlashHint() {
  els.flashBtnLabel.textContent = state.flashComplete
    ? 'Flash again'
    : els.verifyToggle.checked
      ? 'Flash and verify'
      : 'Flash firmware';
  if (!state.envOk) {
    els.flashHint.textContent = 'WebUSB is unavailable. Open this page in Chrome or Edge on HTTPS or localhost.';
    return;
  }
  if (state.loading) {
    els.flashHint.textContent = 'Reading firmware file.';
    return;
  }
  if (state.busy || state.flashing) {
    els.flashHint.textContent = 'An operation is in progress. Do not unplug the Ducky.';
    return;
  }
  if (!state.connected && !state.firmware) {
    els.flashHint.textContent = 'Connect a Ducky and choose a firmware file to continue.';
    return;
  }
  if (!state.connected) {
    els.flashHint.textContent = 'Connect a Ducky in DFU mode to continue.';
    return;
  }
  if (!state.firmware) {
    els.flashHint.textContent = 'Choose a .hex or .bin firmware file to continue.';
    return;
  }
  if (state.flashComplete) {
    els.flashHint.textContent = 'Flash complete. Choose another image to flash again.';
    return;
  }
  const verify = els.verifyToggle.checked;
  els.flashHint.textContent =
    `Ready: ${formatBytes(state.firmware.rangeBytes)} will be ${verify ? 'written and verified' : 'written (verification off)'}.`;
}

function updateControls() {
  const busy = state.busy || state.flashing || state.loading;
  els.connectBtn.hidden = state.connected;
  els.connectBtn.disabled = busy || !state.envOk;
  els.disconnectBtn.hidden = !state.connected;
  els.disconnectBtn.disabled = busy;
  els.refreshBtn.hidden = !state.connected;
  els.refreshBtn.disabled = busy;
  els.resetBtn.hidden = !state.connected;
  els.resetBtn.disabled = busy;

  els.dropZone.disabled = busy;
  els.fileInput.disabled = busy;
  els.removeFileBtn.disabled = busy;
  els.binBase.disabled = busy;
  els.verifyToggle.disabled = busy;
  els.flashBtn.disabled = busy || !state.connected || !state.firmware || !state.envOk;
  els.copyHashBtn.disabled = busy || !state.fileHash;
  els.clearLogBtn.disabled = busy;
  updateFlashHint();
  updateTopStatus();
}

function setBusy(busy) {
  state.busy = busy;
  updateControls();
}

function renderEnvironment() {
  const secure = isSecureContextForUsb() && window.location.protocol !== 'file:';
  const supported = isWebUsbAvailable();
  state.envOk = secure && supported;

  if (!secure) {
    els.envTitle.textContent = 'WebUSB needs HTTPS or localhost.';
    els.envText.textContent =
      'Open this page from an HTTPS deployment or http://localhost. Opening index.html directly with file:// will not work.';
    els.envAlert.hidden = false;
  } else if (!supported) {
    els.envTitle.textContent = 'Use Chrome or Edge.';
    els.envText.textContent =
      'This browser does not implement WebUSB. Firefox and Safari cannot talk to the Ducky bootloader.';
    els.envAlert.hidden = false;
  } else {
    els.envAlert.hidden = true;
  }
  updateControls();
}

function applyStatus(status) {
  els.factState.textContent =
    status.status === DFU_STATUS.OK
      ? stateName(status.state)
      : `${stateName(status.state)}, ${statusName(status.status)}`;

  if (status.state !== DFU_STATE.DFU_IDLE || status.status !== DFU_STATUS.OK) {
    log(
      'warn',
      `Bootloader is ${stateName(status.state)}` +
        (status.status !== DFU_STATUS.OK ? ` with ${statusName(status.status)}` : '') +
        '. It will be recovered before writing.',
    );
  }
}

function renderDevice() {
  if (!state.connected) {
    els.devicePanel.dataset.connected = 'false';
    els.deviceName.textContent = 'No device connected';
    els.deviceSub.textContent = 'Put the Ducky in DFU mode, then connect it.';
    els.factUsb.textContent = 'Not set';
    els.factSerial.textContent = 'Not set';
    els.factInterface.textContent = 'Not set';
    els.factBootloader.textContent = 'Not set';
    els.factFamily.textContent = 'Not set';
    els.factState.textContent = 'Not set';
    updateControls();
    return;
  }

  const info = state.deviceInfo;
  els.devicePanel.dataset.connected = 'true';
  els.deviceName.textContent = state.deviceLabel || 'AT32UC3B DFU bootloader';
  els.deviceSub.textContent =
    `${state.deviceSerial ? `S/N ${state.deviceSerial}, ` : ''}AT32UC3B1256, 256 KiB flash`;
  els.factUsb.textContent = '03eb:2ff6';
  els.factSerial.textContent = state.deviceSerial || 'Not set';
  els.factInterface.textContent =
    `#${state.interfaceNumber ?? 0}, FE/01/` +
    `${(state.interfaceProtocol ?? 0).toString(16).padStart(2, '0').toUpperCase()}`;
  els.factBootloader.textContent = info
    ? `v${info.bootloaderVersion} (0x${info.bootloaderVersion.toString(16).padStart(2, '0').toUpperCase()})`
    : 'not available';
  els.factFamily.textContent = info
    ? `0x${info.family.toString(16).padStart(2, '0').toUpperCase()} / ` +
      `0x${info.productName.toString(16).padStart(2, '0').toUpperCase()}`
    : 'Not set';
  updateControls();
}

function clearDeviceState() {
  els.resultReset.hidden = true;
  state.device = null;
  state.transport = null;
  state.dfu = null;
  state.deviceInfo = null;
  state.deviceLabel = '';
  state.deviceSerial = '';
  state.interfaceNumber = null;
  state.interfaceProtocol = null;
  state.connected = false;
  renderDevice();
}

async function readDeviceStatus() {
  if (!state.dfu) return null;
  try {
    const status = await state.dfu.readStatus();
    applyStatus(status);
    return status;
  } catch (error) {
    log('warn', 'Could not read the DFU status.', error);
    return null;
  }
}

async function connectDevice() {
  if (state.busy || state.flashing || state.loading) return;
  if (!state.envOk) {
    showResult('error', 'WebUSB is unavailable', els.envText.textContent);
    return;
  }

  hideResult();
  setBusy(true);
  let device = null;

  try {
    device = await requestDuckyDevice();
    const opened = await openDucky(device);
    state.device = device;
    state.transport = opened.transport;
    state.dfu = new AtmelDfu(opened.transport, {
      onLog: (level, message, detail) => log(level, message, detail),
    });
    state.deviceLabel = opened.productName || 'AT32UC3B DFU bootloader';
    state.deviceSerial = opened.serialNumber || '';
    state.interfaceNumber = opened.interfaceNumber;
    state.interfaceProtocol = opened.interfaceProtocol;
    state.connected = true;
    state.deviceInfo = null;
    state.authorizedCount = Math.max(state.authorizedCount, 1);
    renderDevice();
    log('ok', `Connected to ${state.deviceLabel}${state.deviceSerial ? ` (S/N ${state.deviceSerial})` : ''}.`);
    if (opened.descriptorFallback) {
      log('warn', 'WebUSB did not expose the DFU class fields; using interface ' + opened.interfaceNumber + '.');
    }
    log('debug', `USB descriptor: ${opened.descriptorSummary || 'unavailable'}`);
    announce(`Connected to ${state.deviceLabel}.`);

    try {
      const info = await state.dfu.readDeviceInfo();
      state.deviceInfo = info;
      renderDevice();
      log(
        'info',
        `Bootloader v${info.bootloaderVersion}; family 0x${info.family
          .toString(16)
          .padStart(2, '0')
          .toUpperCase()}; product 0x${info.productName
          .toString(16)
          .padStart(2, '0')
          .toUpperCase()}.`,
      );
    } catch (error) {
      log('warn', 'Device information could not be read; flashing is still available.', error);
    }

    await readDeviceStatus();
  } catch (error) {
    if (error?.code === 'USER_CANCELLED') {
      log('info', 'No device selected.');
    } else {
      log('error', 'Could not connect to the Ducky.', error);
      showResult('error', 'Could not connect', friendlyDeviceError(error));
    }
    if (device && device.opened) {
      try {
        await device.close();
      } catch {
        // The device may already be gone.
      }
    }
    clearDeviceState();
  } finally {
    setBusy(false);
    if (state.connected) {
      (state.firmware ? els.flashBtn : els.dropZone).focus();
    }
  }
}

async function disconnectDevice() {
  if (state.busy || state.flashing || state.loading) return;
  setBusy(true);
  const transport = state.transport;
  try {
    if (transport) {
      const errors = await transport.close();
      if (errors.length > 0) {
        log('warn', 'The Ducky did not release cleanly. Unplug and replug it if it stays busy.', errors[0]);
      }
    }
    log('info', 'Disconnected from the Ducky.');
  } catch (error) {
    log('warn', 'Disconnect reported an error.', error);
  } finally {
    clearDeviceState();
    setBusy(false);
    els.connectBtn.focus();
  }
}

async function refreshDeviceStatus() {
  if (state.busy || state.flashing || state.loading || !state.dfu) return;
  setBusy(true);
  try {
    const status = await readDeviceStatus();
    if (status) {
      log(
        'debug',
        `Status refresh: ${stateName(status.state)} / ${statusName(status.status)}.`,
      );
    }
  } finally {
    setBusy(false);
  }
}

async function resetDevice() {
  if (state.busy || state.flashing || state.loading || !state.dfu) return;
  hideResult();
  setBusy(true);
  try {
    const result = await state.dfu.resetDevice();
    if (!result.committed) {
      log('warn', 'The reset command was not acknowledged.');
      showResult(
        'warn',
        'Reset not confirmed',
        'Unplug the Ducky and plug it back in to reset it.',
        { reset: state.connected },
      );
      return;
    }
    log('ok', 'Reset command sent to the bootloader.');
    showResult(
      'success',
      'Reset command sent',
      result.disconnected
        ? 'The Ducky disconnected from DFU. Unplug and replug it if it does not appear as a keyboard.'
        : 'Unplug and replug the Ducky if it does not start.',
    );
    if (result.disconnected) clearDeviceState();
  } catch (error) {
    log('error', 'Reset failed.', error);
    showResult('error', 'Reset failed', friendlyFlashError(error), { reset: state.connected });
  } finally {
    setBusy(false);
  }
}

function onUsbDisconnect(event) {
  if (!state.device || event.device !== state.device) return;
  const wasFlashing = state.flashing;
  log(
    wasFlashing ? 'warn' : 'info',
    wasFlashing ? 'Ducky disconnected during the operation.' : 'Ducky disconnected.',
  );
  closeConfirmDialog();
  els.resultReset.hidden = true;
  state.device = null;
  state.transport = null;
  state.dfu = null;
  state.deviceInfo = null;
  state.deviceLabel = '';
  state.deviceSerial = '';
  state.interfaceNumber = null;
  state.interfaceProtocol = null;
  state.connected = false;
  renderDevice();
  updateControls();
  if (!els.successDialog?.open) els.connectBtn.focus();
}

function renderFirmwareError(message) {
  els.fileCard.hidden = false;
  els.fileBadge.textContent = state.fileFormat === 'bin' ? 'Bin' : state.fileFormat === 'hex' ? 'Hex' : 'File';
  els.fileName.textContent = state.rawName || state.firmware?.filename || 'firmware';
  els.fileName.title = state.rawName || state.firmware?.filename || 'firmware';
  els.fileMeta.textContent = `${formatBytes(state.fileBytes)} file, not ready to flash`;
  els.fileHash.textContent = shortHash(state.fileHash);
  els.fileHash.title = state.fileHash;
  els.fileRange.textContent = 'Not loaded';
  els.fileSize.textContent = 'Not loaded';
  els.fileRecords.textContent = 'Not loaded';
  els.fileIgnored.textContent = 'Not loaded';
  els.fileStart.textContent = 'Not loaded';
  els.binBaseRow.hidden = state.fileFormat !== 'bin';
  els.fileWarnings.hidden = false;
  els.fileWarnings.replaceChildren();
  const div = document.createElement('div');
  div.textContent = message;
  els.fileWarnings.append(div);
  els.formatPill.textContent =
    state.fileFormat === 'bin' ? '.bin' : state.fileFormat === 'hex' ? '.hex' : '.hex / .bin';
  updateControls();
}

function renderFirmware() {
  const fw = state.firmware;
  if (!fw) {
    if (state.rawBytes) {
      renderFirmwareError(state.firmwareError?.message || 'Firmware is not ready.');
    } else {
      els.fileCard.hidden = true;
      els.fileWarnings.hidden = true;
      els.binBaseRow.hidden = true;
      els.formatPill.textContent = '.hex / .bin';
    }
    updateControls();
    return;
  }

  els.fileCard.hidden = false;
  els.fileBadge.textContent = fw.format === 'bin' ? 'Bin' : 'Hex';
  els.fileName.textContent = fw.filename || state.rawName || 'firmware';
  els.fileName.title = fw.filename || state.rawName || 'firmware';
  els.fileMeta.textContent =
    `${fw.format === 'hex' ? 'Intel HEX' : 'Raw binary'}, ` +
    `${formatBytes(fw.fileBytes)} file, ${formatCount(fw.dataBytes)} B data`;
  els.fileHash.textContent = shortHash(state.fileHash);
  els.fileHash.title = state.fileHash;
  els.fileRange.textContent =
    `${formatAddress(FLASH_BASE + fw.programStart)} to ` +
    `${formatAddress(FLASH_BASE + fw.programEnd - 1)}`;
  els.fileSize.textContent =
    `${formatBytes(fw.dataBytes)} data / ${formatBytes(fw.rangeBytes)} programmed`;
  els.fileRecords.textContent = `${formatCount(fw.records)} (${formatCount(fw.dataRecords)} data)`;
  els.fileIgnored.textContent = fw.ignoredBootloaderBytes
    ? `${formatCount(fw.ignoredBootloaderBytes)} ignored`
    : 'None';
  els.fileStart.textContent = fw.startAddress != null ? formatAddress(fw.startAddress) : 'Not set';
  els.binBaseRow.hidden = fw.format !== 'bin';
  els.formatPill.textContent = fw.format === 'bin' ? '.bin' : '.hex';

  els.fileWarnings.replaceChildren();
  if (fw.warnings.length > 0) {
    const list = document.createElement('ul');
    for (const warning of fw.warnings) {
      const item = document.createElement('li');
      item.textContent = warning;
      list.append(item);
    }
    els.fileWarnings.append(list);
    els.fileWarnings.hidden = false;
  } else {
    els.fileWarnings.hidden = true;
  }

  updateControls();
}

async function sha256(bytes) {
  if (!globalThis.crypto?.subtle) return '';
  const digest = await crypto.subtle.digest('SHA-256', bytes);
  const view = new Uint8Array(digest);
  return Array.from(view, (byte) => byte.toString(16).padStart(2, '0')).join('');
}

async function loadFirmwareFromRaw({ announce = true, quiet = false } = {}) {
  if (!state.rawBytes || state.busy || state.flashing) return;
  try {
    const firmware = parseFirmware(state.rawName, state.rawBytes, {
      baseAddress: els.binBase.value,
    });
    state.firmware = firmware;
    state.firmwareError = null;
    state.flashComplete = false;
    renderFirmware();
    if (announce) {
      log(
        'info',
        `Loaded ${firmware.filename}: ${formatBytes(firmware.fileBytes)}, ` +
          `${formatAddress(FLASH_BASE + firmware.programStart)} to ` +
          `${formatAddress(FLASH_BASE + firmware.programEnd - 1)}.`,
      );
      for (const warning of firmware.warnings) log('warn', warning);
    }
    hideResult();
  } catch (error) {
    state.firmware = null;
    state.firmwareError = error;
    renderFirmware();
    if (!quiet) {
      log('error', 'Firmware rejected.', error);
      showResult('error', 'Firmware rejected', error.message);
    }
  }
}

async function handleFile(file) {
  if (state.busy || state.flashing || state.loading) return;
  if (!file) return;

  if (file.size === 0) {
    clearFirmwareState();
    showResult('error', 'Empty file', 'Choose a non-empty .hex or .bin firmware file.');
    els.fileInput.value = '';
    return;
  }
  if (file.size > MAX_FILE_BYTES) {
    clearFirmwareState();
    showResult(
      'error',
      'File is too large',
      `Firmware files larger than ${formatBytes(MAX_FILE_BYTES)} are not accepted.`,
    );
    els.fileInput.value = '';
    return;
  }

  const generation = ++state.loadGeneration;
  state.loading = true;
  state.firmware = null;
  state.firmwareError = null;
  state.rawBytes = null;
  state.rawName = '';
  state.fileFormat = null;
  state.fileHash = '';
  state.fileBytes = 0;
  renderFirmware();
  updateControls();
  hideResult();

  try {
    const buffer = await file.arrayBuffer();
    if (generation !== state.loadGeneration) return;
    const bytes = new Uint8Array(buffer);
    let hash = '';
    try {
      hash = await sha256(bytes);
    } catch (error) {
      log('warn', 'Could not compute the file hash.', error);
    }
    if (generation !== state.loadGeneration) return;

    state.rawBytes = bytes;
    state.rawName = file.name;
    state.fileBytes = bytes.length;
    state.fileFormat = detectFormat(file.name, bytes);
    state.fileHash = hash;
    state.firmware = null;
    state.firmwareError = null;
    state.flashComplete = false;
    await loadFirmwareFromRaw();
    if (state.firmware) {
      log('debug', `File hash: ${state.fileHash || 'unavailable'}`);
      announce(`Firmware loaded: ${state.firmware.filename || file.name}.`);
      if (state.connected && window.matchMedia?.('(max-width: 760px)').matches) {
        els.flashBtn.scrollIntoView({
          block: 'center',
          behavior: window.matchMedia?.('(prefers-reduced-motion: reduce)').matches ? 'auto' : 'smooth',
        });
      }
    }
  } catch (error) {
    if (generation !== state.loadGeneration) return;
    state.firmware = null;
    state.firmwareError = error;
    renderFirmware();
    log('error', 'Could not read the firmware file.', error);
    showResult('error', 'Could not read the file', error.message);
  } finally {
    if (generation === state.loadGeneration) {
      state.loading = false;
      updateControls();
    }
    els.fileInput.value = '';
  }
}

function clearFirmwareState() {
  state.firmware = null;
  state.firmwareError = null;
  state.rawBytes = null;
  state.rawName = '';
  state.fileFormat = null;
  state.fileHash = '';
  state.fileBytes = 0;
  state.flashComplete = false;
  renderFirmware();
  updateControls();
}

function removeFirmware() {
  if (state.busy || state.flashing || state.loading) return;
  clearFirmwareState();
  hideResult();
  resetProgress();
  els.dropZone.focus();
  log('info', 'Firmware file removed.');
}

let baseParseTimer = null;

function flushBaseParse() {
  if (baseParseTimer != null) {
    clearTimeout(baseParseTimer);
    baseParseTimer = null;
  }
  if (state.fileFormat === 'bin' && state.rawBytes && !state.busy && !state.flashing && !state.loading) {
    void loadFirmwareFromRaw({ announce: false, quiet: true });
  }
}

function onBaseAddressInput() {
  if (state.fileFormat !== 'bin' || !state.rawBytes || state.busy || state.flashing || state.loading) return;
  clearTimeout(baseParseTimer);
  baseParseTimer = setTimeout(() => {
    baseParseTimer = null;
    if (!state.busy && !state.flashing && !state.loading) {
      void loadFirmwareFromRaw({ announce: false, quiet: true });
    }
  }, 220);
}

function updateConfirmDialog() {
  const fw = state.firmware;
  if (!fw) return;
  els.confirmLede.textContent = els.verifyToggle.checked
    ? 'The application flash will be erased, written, and read back for verification. The protected bootloader is never touched.'
    : 'The application flash will be erased and written. Verification is disabled, so a write error would not be detected.';
  els.confirmFlash.textContent = els.verifyToggle.checked ? 'Erase, flash and verify' : 'Erase and flash';
  els.confirmDevice.textContent =
    `${state.deviceLabel || 'AT32UC3B DFU'}${state.deviceSerial ? `, S/N ${state.deviceSerial}` : ''}`;
  els.confirmFile.textContent = `${fw.filename || state.rawName}, ${formatBytes(fw.fileBytes)}`;
  els.confirmFile.title = fw.filename || state.rawName;
  if (fw.ignoredBootloaderBytes > 0) {
    els.confirmWarning.hidden = false;
    els.confirmWarning.textContent =
      `${formatCount(fw.ignoredBootloaderBytes)} bytes in the protected bootloader region ` +
      'will be ignored and never written.';
  } else {
    els.confirmWarning.hidden = true;
    els.confirmWarning.textContent = '';
  }
  els.confirmRange.textContent =
    `${formatAddress(FLASH_BASE + fw.programStart)} to ` +
    `${formatAddress(FLASH_BASE + fw.programEnd - 1)}`;
  els.confirmHash.textContent = shortHash(state.fileHash);
  els.confirmHash.title = state.fileHash;
}

function openConfirmDialog() {
  if (state.busy || state.flashing || state.loading) return;
  flushBaseParse();
  if (!state.connected || !state.firmware || !state.envOk) {
    showResult(
      'error',
      'Not ready',
      !state.connected
        ? 'Connect the Ducky in DFU mode first.'
        : !state.firmware
          ? 'Choose a valid firmware file first.'
          : 'WebUSB is unavailable in this browser.',
    );
    return;
  }
  if (els.confirmDialog.open) return;
  updateConfirmDialog();
  els.confirmCheck.checked = false;
  els.confirmFlash.disabled = true;
  els.confirmDialog.showModal();
  els.confirmCancel.focus();
}

function closeConfirmDialog() {
  if (els.confirmDialog.open) els.confirmDialog.close();
}

function startFlash() {
  if (state.busy || state.flashing || state.loading) return;
  const dfu = state.dfu;
  const fw = state.firmware;
  if (!dfu || !fw || !state.connected) {
    showResult(
      'error',
      'Not ready',
      'Connect the Ducky and choose a valid firmware file before flashing.',
    );
    return;
  }

  const verify = els.verifyToggle.checked;
  const start = fw.programStart;
  const end = fw.programEnd;
  const total = end - start;

  hideResult();
  state.flashing = true;
  state.verified = false;
  state.wrote = false;
  state.flashComplete = false;
  setBusy(true);
  els.progress.hidden = false;
  els.progressWarning.hidden = false;
  els.progress.focus();
  els.progressTime.textContent = '0.0 s';
  startTimer();
  setStage('erase', 0, 1);
  log(
    'info',
    `Flashing ${fw.filename || state.rawName} to ${formatAddress(FLASH_BASE + start)} to ` +
      `${formatAddress(FLASH_BASE + end - 1)} (${formatBytes(total)}).`,
  );

  void (async () => {
    try {
      await dfu.eraseAll({ onProgress: (done, count) => setStage('erase', done, count) });
      setStage('erase', 1, 1);

      setStage('blank', 0, 1);
      log('info', 'Blank-checking flash');
      await dfu.blankCheck(start, end, {
        onProgress: (done, count) => setStage('blank', done, count),
      });
      setStage('blank', 1, 1);

      setStage('program', 0, 1);
      log('info', `Writing ${formatBytes(total)}`);
      await dfu.program(fw.image, start, end, {
        onProgress: (done, count) => {
          state.wrote = true;
          setStage('program', done, count);
        },
      });
      state.wrote = true;
      setStage('program', 1, 1);

      if (verify) {
        setStage('verify', 0, 1);
        log('info', 'Verifying flash');
        await dfu.verify(fw.image, start, end, {
          onProgress: (done, count) => setStage('verify', done, count),
        });
        state.verified = true;
        setStage('verify', 1, 1);
      } else {
        log('warn', 'Verification skipped by user.');
      }

      setStage('start', 0, 1);
      const startResult = await dfu.startApplication();
      if (!startResult.committed) {
        els.progressWarning.hidden = true;
        els.progressStage.textContent = 'Start not confirmed';
        els.progressBytes.textContent = 'Replug';
        log('warn', 'The start command was not acknowledged; the Ducky must be replugged.');
        showResult(
          'warn',
          verify ? 'Flashed and verified, start it manually.' : 'Firmware written, start it manually.',
          'The Ducky disconnected before the start command was confirmed. Unplug it and plug it back in to start the new firmware.',
          { reset: state.connected },
        );
        return;
      }
      if (startResult.disconnected) {
        log('ok', 'Ducky rebooted and disconnected from DFU as expected.');
      }
      setProgress(100);
      els.progressStage.textContent = 'Complete';
      els.progressBytes.textContent = 'Done';
      els.progressWarning.hidden = true;
      state.flashComplete = true;
      log('ok', 'Flash complete.');
      showResult(
        'success',
        verify ? 'Firmware flashed and verified.' : 'Firmware flashed.',
        verify
          ? 'The Ducky should reboot as a USB keyboard. If it stays in DFU mode, unplug it and plug it back in.'
          : 'Verification was disabled. Unplug and replug the Ducky to start the new firmware.',
      );
      if (els.successDialog && !els.successDialog.open) {
        els.successDialog.showModal();
        els.successClose.focus();
      }
    } catch (error) {
      els.progressWarning.hidden = true;
      els.progressStage.textContent = state.stage === 'start' ? 'Start not confirmed' : 'Stopped';
      log('error', 'Flash operation failed.', error);
      log('debug', error?.stack || 'No stack trace available.');

      if (error?.code === 'START_NOT_ACKNOWLEDGED') {
        showResult(
          'warn',
          state.verified ? 'Flashed and verified, start it manually.' : 'Firmware written, start it manually.',
          `${error.message} ${state.verified ? 'The read-back verification already succeeded.' : ''}`.trim(),
          { reset: state.connected },
        );
      } else if (state.stage === 'start' && state.wrote) {
        showResult(
          'warn',
          state.verified ? 'Flashed and verified, automatic start failed.' : 'Firmware written, automatic start failed.',
          'The image was written. Unplug and replug the Ducky to start it. If it does not start, reconnect in DFU mode and retry.',
          { reset: state.connected },
        );
      } else {
        showResult('error', 'Flash failed', friendlyFlashError(error), {
          reset: state.connected,
        });
      }
    } finally {
      state.flashing = false;
      stopTimer();
      setBusy(false);
      if (!state.connected && !els.successDialog?.open) els.connectBtn.focus();
    }
  })();
}

function clearLog() {
  els.log.replaceChildren();
  els.logEmpty.hidden = false;
  log('info', 'Log cleared.');
}

let copyResetTimer = null;

async function copyHash() {
  if (!state.fileHash) return;
  try {
    await navigator.clipboard.writeText(state.fileHash);
    clearTimeout(copyResetTimer);
    els.copyHashBtn.textContent = 'Copied';
    copyResetTimer = setTimeout(() => {
      els.copyHashBtn.textContent = 'Copy';
      copyResetTimer = null;
    }, 1200);
  } catch (error) {
    log('warn', 'Could not copy the hash to the clipboard.', error);
    showResult('warn', 'Copy failed', 'Select the SHA-256 text manually and copy it.');
  }
}

function wireEvents() {
  els.connectBtn.addEventListener('click', () => {
    void connectDevice();
  });
  els.disconnectBtn.addEventListener('click', () => {
    void disconnectDevice();
  });
  els.refreshBtn.addEventListener('click', () => {
    void refreshDeviceStatus();
  });
  els.resetBtn.addEventListener('click', () => {
    void resetDevice();
  });
  els.resultReset.addEventListener('click', () => {
    void resetDevice();
  });
  els.resultDismiss.addEventListener('click', () => {
    hideResult();
    (els.flashBtn.disabled ? els.dropZone : els.flashBtn).focus();
  });

  els.dropZone.addEventListener('click', () => {
    if (!state.busy && !state.flashing) els.fileInput.click();
  });
  els.fileInput.addEventListener('change', () => {
    const file = els.fileInput.files?.[0];
    if (file) void handleFile(file);
  });

  for (const eventName of ['dragenter', 'dragover']) {
    els.dropZone.addEventListener(eventName, (event) => {
      event.preventDefault();
      if (state.busy || state.flashing) return;
      if (event.dataTransfer?.types?.includes('Files')) {
        els.dropZone.classList.add('is-dragover');
        if (event.dataTransfer) event.dataTransfer.dropEffect = 'copy';
      }
    });
  }
  els.dropZone.addEventListener('dragleave', () => {
    els.dropZone.classList.remove('is-dragover');
  });
  els.dropZone.addEventListener('drop', (event) => {
    event.preventDefault();
    els.dropZone.classList.remove('is-dragover');
    if (state.busy || state.flashing) return;
    const files = event.dataTransfer?.files;
    if (!files || files.length === 0) return;
    if (files.length > 1) {
      showResult('error', 'Choose one file', 'Drop a single .hex or .bin firmware file.');
      return;
    }
    void handleFile(files[0]);
  });
  window.addEventListener('dragover', (event) => event.preventDefault());
  window.addEventListener('drop', (event) => event.preventDefault());

  els.removeFileBtn.addEventListener('click', removeFirmware);
  els.binBase.addEventListener('input', onBaseAddressInput);
  els.copyHashBtn.addEventListener('click', () => {
    void copyHash();
  });

  els.verifyToggle.addEventListener('change', () => {
    updateFlashHint();
    if (els.confirmDialog.open) updateConfirmDialog();
  });

  els.flashBtn.addEventListener('click', openConfirmDialog);
  els.confirmCancel.addEventListener('click', closeConfirmDialog);
  els.confirmCheck.addEventListener('change', () => {
    els.confirmFlash.disabled = !els.confirmCheck.checked;
  });
  els.confirmFlash.addEventListener('click', () => {
    if (!els.confirmCheck.checked) return;
    closeConfirmDialog();
    startFlash();
  });
  els.confirmDialog.addEventListener('cancel', (event) => {
    if (state.flashing) event.preventDefault();
  });
  els.successClose.addEventListener('click', () => {
    els.successDialog.close();
    if (!state.connected) els.connectBtn.focus();
  });

  els.verboseToggle.addEventListener('change', () => {
    state.verbose = els.verboseToggle.checked;
    log('info', state.verbose ? 'Verbose logging enabled.' : 'Verbose logging disabled.');
  });
  els.clearLogBtn.addEventListener('click', clearLog);

  window.addEventListener('beforeunload', (event) => {
    if (state.flashing) {
      event.preventDefault();
      event.returnValue = '';
    }
  });
}

async function init() {
  renderEnvironment();
  renderDevice();
  wireEvents();

  if (isWebUsbAvailable()) {
    navigator.usb.addEventListener('disconnect', onUsbDisconnect);
    navigator.usb.addEventListener('connect', () => {
      log('debug', 'A USB device was connected.');
    });
    state.authorizedCount = (await getAuthorizedDuckies()).length;
    if (state.authorizedCount > 0 && !state.connected) {
      updateTopStatus();
    }
  }

  updateControls();
  log('info', 'Ready.');
}

void init().catch((error) => {
  log('error', 'The flasher failed to initialize.', error);
  showResult('error', 'Initialization failed', error.message);
});
