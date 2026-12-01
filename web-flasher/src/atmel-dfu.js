/*
 * Atmel FLIP v2 / DFU 1.1 command driver.
 *
 * The AT32UC3B factory bootloader speaks the DFU class protocol, but its
 * firmware-update commands are Atmel-specific payloads inside DFU_DNLOAD.
 * The sequence and byte framing here mirror dfu-programmer's AVR32 path:
 *
 *   1. DFU_DNLOAD {04 00 FF}                  erase all application flash
 *   2. DFU_DNLOAD {06 03 00 00}               select flash
 *   3. DFU_DNLOAD {06 03 01 hi lo}            select 64 KiB bank
 *   4. DFU_DNLOAD 64-byte header + data + 16-byte suffix
 *   5. DFU_DNLOAD {03 00 start end} + UPLOAD  read back for blank/verify
 *   6. DFU_DNLOAD {04 03 01 00 00} + empty    start application
 *
 * All DFU_DNLOAD and DFU_UPLOAD transfers share a monotonically increasing
 * 16-bit block number, exactly as dfu-programmer does.
 */

import { FLASH_START, FLASH_END, formatHex } from './hex.js?v=20261201.2';

export const USB_VID = 0x03eb;
export const USB_PID = 0x2ff6;

export const DFU_REQUEST = Object.freeze({
  DETACH: 0,
  DNLOAD: 1,
  UPLOAD: 2,
  GETSTATUS: 3,
  CLRSTATUS: 4,
  GETSTATE: 5,
  ABORT: 6,
});

export const DFU_STATE = Object.freeze({
  APP_IDLE: 0x00,
  APP_DETACH: 0x01,
  DFU_IDLE: 0x02,
  DOWNLOAD_SYNC: 0x03,
  DOWNLOAD_BUSY: 0x04,
  DOWNLOAD_IDLE: 0x05,
  MANIFEST_SYNC: 0x06,
  MANIFEST: 0x07,
  MANIFEST_WAIT_RESET: 0x08,
  UPLOAD_IDLE: 0x09,
  ERROR: 0x0a,
});

export const DFU_STATUS = Object.freeze({
  OK: 0x00,
  ERR_TARGET: 0x01,
  ERR_FILE: 0x02,
  ERR_WRITE: 0x03,
  ERR_ERASE: 0x04,
  ERR_CHECK_ERASED: 0x05,
  ERR_PROG: 0x06,
  ERR_VERIFY: 0x07,
  ERR_ADDRESS: 0x08,
  ERR_NOTDONE: 0x09,
  ERR_FIRMWARE: 0x0a,
  ERR_VENDOR: 0x0b,
  ERR_USBR: 0x0c,
  ERR_POR: 0x0d,
  ERR_UNKNOWN: 0x0e,
  ERR_STALLEDPKT: 0x0f,
});

export const CHUNK_SIZE = 0x400;
export const BLOCK_HEADER_SIZE = 64;
export const SUFFIX_SIZE = 16;

const STATUS_NAMES = {
  0x00: 'OK',
  0x01: 'errTARGET',
  0x02: 'errFILE',
  0x03: 'errWRITE',
  0x04: 'errERASE',
  0x05: 'errCHECK_ERASED',
  0x06: 'errPROG',
  0x07: 'errVERIFY',
  0x08: 'errADDRESS',
  0x09: 'errNOTDONE',
  0x0a: 'errFIRMWARE',
  0x0b: 'errVENDOR',
  0x0c: 'errUSBR',
  0x0d: 'errPOR',
  0x0e: 'errUNKNOWN',
  0x0f: 'errSTALLEDPKT',
};

const STATE_NAMES = {
  0x00: 'appIDLE',
  0x01: 'appDETACH',
  0x02: 'dfuIDLE',
  0x03: 'dfuDNLOAD-SYNC',
  0x04: 'dfuDNBUSY',
  0x05: 'dfuDNLOAD-IDLE',
  0x06: 'dfuMANIFEST-SYNC',
  0x07: 'dfuMANIFEST',
  0x08: 'dfuMANIFEST-WAIT-RESET',
  0x09: 'dfuUPLOAD-IDLE',
  0x0a: 'dfuERROR',
};

const START_APPLICATION = Uint8Array.of(0x04, 0x03, 0x01, 0x00, 0x00);
const RESET_DEVICE = Uint8Array.of(0x04, 0x03, 0x00);
const ERASE_APPLICATION = Uint8Array.of(0x04, 0x00, 0xff);
const SELECT_FLASH = Uint8Array.of(0x06, 0x03, 0x00, 0x00);

/*
 * dfu-programmer's AVR32 flash block suffix: CRC 0, suffix length 16, "DFU",
 * DFU 1.1, then unset VID/PID/release fields (0xFFFF each).
 */
const DFU_SUFFIX = Uint8Array.of(
  0x00, 0x00, 0x00, 0x00,
  0x10,
  0x44, 0x46, 0x55,
  0x01, 0x10,
  0xff, 0xff,
  0xff, 0xff,
  0xff, 0xff,
);

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

export function stateName(state) {
  return STATE_NAMES[state] ?? `state 0x${Number(state).toString(16)}`;
}

export function statusName(status) {
  return STATUS_NAMES[status] ?? `status 0x${Number(status).toString(16)}`;
}

export class DfuError extends Error {
  constructor(message, { code = 'DFU_ERROR', status = null, state = null, address = null, cause = null } = {}) {
    super(message, cause ? { cause } : undefined);
    this.name = 'DfuError';
    this.code = code;
    this.status = status;
    this.state = state;
    this.address = address;
  }
}

export class DfuStallError extends DfuError {
  constructor(message, options = {}) {
    super(message, { ...options, code: options.code ?? 'USB_STALL' });
    this.name = 'DfuStallError';
  }
}

export class DfuTimeoutError extends DfuError {
  constructor(message, options = {}) {
    super(message, { ...options, code: options.code ?? 'DFU_TIMEOUT' });
    this.name = 'DfuTimeoutError';
  }
}

function validateRange(start, end) {
  if (!Number.isInteger(start) || !Number.isInteger(end)) {
    throw new TypeError('Flash range must be integer addresses.');
  }
  if (start < FLASH_START || end > FLASH_END || start >= end) {
    throw new RangeError(
      `Flash range ${formatHex(start)} to ${formatHex(end)} is outside the application area ` +
        `${formatHex(FLASH_START)} to ${formatHex(FLASH_END)}.`,
    );
  }
}

function validateChunkSize(size) {
  if (!Number.isInteger(size) || size < 64 || size > CHUNK_SIZE || size % 64 !== 0) {
    throw new RangeError('Chunk size must be a multiple of 64 between 64 and 1024 bytes.');
  }
  return size;
}

/**
 * Transport contract:
 *   download(block, data | null) -> Promise<number>
 *   upload(block, length)       -> Promise<Uint8Array>
 *   getStatus()                 -> Promise<Uint8Array(6)>
 *   clearStatus()               -> Promise<void>
 *   abort()                     -> Promise<void>
 *
 * The WebUSB implementation lives in usb.js; tests use an in-memory fake.
 */
export class AtmelDfu {
  constructor(transport, { chunkSize = CHUNK_SIZE, onLog = () => {} } = {}) {
    if (!transport || typeof transport.download !== 'function' || typeof transport.upload !== 'function') {
      throw new TypeError('A DFU transport is required.');
    }
    this.transport = transport;
    this.chunkSize = validateChunkSize(chunkSize);
    this.transaction = 0;
    this.onLog = typeof onLog === 'function' ? onLog : () => {};
  }

  #log(level, message, detail) {
    try {
      this.onLog(level, message, detail);
    } catch {
      // Logging must never break a flashing operation.
    }
  }

  #nextBlock() {
    const block = this.transaction;
    this.transaction = (this.transaction + 1) & 0xffff;
    return block;
  }

  #wrap(error, context) {
    if (error instanceof DfuError) return error;
    const suffix = error && error.message ? `: ${error.message}` : '';
    return new DfuError(`${context} failed${suffix}`, {
      code: 'USB_TRANSFER',
      cause: error instanceof Error ? error : undefined,
    });
  }

  async sendDownload(data, label) {
    const block = this.#nextBlock();
    const length = data ? data.length : 0;
    this.#log('debug', `DNLOAD block ${block}: ${label} (${length} B)`);
    try {
      return await this.transport.download(block, data ?? null);
    } catch (error) {
      throw this.#wrap(error, label);
    }
  }

  async sendUpload(length, label) {
    const block = this.#nextBlock();
    this.#log('debug', `UPLOAD block ${block}: ${label} (${length} B)`);
    try {
      const data = await this.transport.upload(block, length);
      if (!(data instanceof Uint8Array) || data.length !== length) {
        throw new DfuError(
          `${label} returned ${data ? data.length : 0} bytes, expected ${length}.`,
          { code: 'SHORT_READ' },
        );
      }
      return data;
    } catch (error) {
      throw this.#wrap(error, label);
    }
  }

  async getStatus() {
    let raw;
    try {
      raw = await this.transport.getStatus();
    } catch (error) {
      throw this.#wrap(error, 'DFU_GETSTATUS');
    }
    if (!(raw instanceof Uint8Array) || raw.length !== 6) {
      throw new DfuError('DFU_GETSTATUS returned an invalid status packet.', {
        code: 'BAD_STATUS_PACKET',
      });
    }
    return {
      status: raw[0],
      pollTimeout: raw[1] | (raw[2] << 8) | (raw[3] << 16),
      state: raw[4],
      iString: raw[5],
      raw,
    };
  }

  async readStatus() {
    return this.getStatus();
  }

  async clearStatus() {
    this.#log('debug', 'DFU_CLRSTATUS');
    try {
      await this.transport.clearStatus();
    } catch (error) {
      throw this.#wrap(error, 'DFU_CLRSTATUS');
    }
  }

  async abort() {
    this.#log('debug', 'DFU_ABORT');
    try {
      await this.transport.abort();
    } catch (error) {
      throw this.#wrap(error, 'DFU_ABORT');
    }
  }

  /**
   * Recover from a previous aborted/errored session and require dfuIDLE/OK.
   * Mirrors dfu-programmer's dfu_make_idle() state handling.
   */
  async makeIdle({ timeoutMs = 15000 } = {}) {
    const deadline = Date.now() + timeoutMs;
    let lastError = null;

    for (let attempt = 0; attempt < 10; attempt += 1) {
      let status;
      try {
        status = await this.getStatus();
      } catch (error) {
        lastError = error;
        // A stale/stalled session can reject GETSTATUS once.  Give the
        // bootloader a chance to return to idle before giving up.
        try {
          await this.clearStatus();
        } catch (clearError) {
          lastError = clearError;
        }
        try {
          await this.abort();
        } catch {
          // Best effort.
        }
        if (Date.now() > deadline) break;
        await sleep(25);
        continue;
      }

      this.#log(
        'debug',
        `DFU state ${stateName(status.state)}, status ${statusName(status.status)}` +
          (status.pollTimeout ? `, poll ${status.pollTimeout} ms` : ''),
      );

      if (status.state === DFU_STATE.DFU_IDLE && status.status === DFU_STATUS.OK) {
        return status;
      }

      if (status.status !== DFU_STATUS.OK || status.state === DFU_STATE.ERROR) {
        try {
          await this.clearStatus();
        } catch (error) {
          lastError = error;
        }
        continue;
      }

      switch (status.state) {
        case DFU_STATE.DOWNLOAD_SYNC:
        case DFU_STATE.DOWNLOAD_IDLE:
        case DFU_STATE.MANIFEST_SYNC:
        case DFU_STATE.UPLOAD_IDLE:
          try {
            await this.abort();
          } catch (error) {
            lastError = error;
          }
          break;

        case DFU_STATE.DOWNLOAD_BUSY:
          await sleep(Math.min(Math.max(status.pollTimeout, 10), 1000));
          break;

        case DFU_STATE.MANIFEST:
        case DFU_STATE.MANIFEST_WAIT_RESET:
          throw new DfuError(
            'The Ducky is manifesting a previous update. Unplug it, then plug it back in while ' +
              'holding the button to enter DFU mode.',
            { code: 'MANIFESTING', state: status.state },
          );

        case DFU_STATE.APP_IDLE:
        case DFU_STATE.APP_DETACH:
          throw new DfuError(
            'The connected device is running an application, not the DFU bootloader.',
            { code: 'NOT_IN_DFU', state: status.state },
          );

        default:
          throw new DfuError(
            `The bootloader is in an unexpected state (${stateName(status.state)}). ` +
              'Unplug it and enter DFU mode again.',
            { code: 'UNEXPECTED_STATE', state: status.state },
          );
      }

      if (Date.now() > deadline) break;
    }

    throw new DfuTimeoutError(
      'Could not put the DFU bootloader into the idle state.' +
        (lastError && lastError.message ? ` ${lastError.message}` : ''),
      { code: 'IDLE_TIMEOUT', cause: lastError instanceof Error ? lastError : undefined },
    );
  }

  async #waitForSettled({ label, timeoutMs = 20000, allowedStates = [DFU_STATE.DFU_IDLE, DFU_STATE.DOWNLOAD_IDLE] }) {
    const deadline = Date.now() + timeoutMs;
    for (;;) {
      const status = await this.getStatus();
      this.#log(
        'debug',
        `${label}: state ${stateName(status.state)}, status ${statusName(status.status)}`,
      );

      if (status.status !== DFU_STATUS.OK) {
        throw new DfuError(
          `${label} failed: bootloader reported ${statusName(status.status)}.`,
          { code: 'DFU_STATUS', status: status.status, state: status.state },
        );
      }
      if (allowedStates.includes(status.state)) return status;
      if (status.state === DFU_STATE.ERROR) {
        throw new DfuError(`${label} failed: the bootloader entered dfuERROR.`, {
          code: 'DFU_ERROR_STATE',
          state: status.state,
        });
      }

      if (Date.now() > deadline) {
        try {
          await this.abort();
        } catch {
          // Best effort; the original timeout is the useful error.
        }
        throw new DfuTimeoutError(`${label} timed out.`, { code: 'OPERATION_TIMEOUT' });
      }

      await sleep(Math.min(Math.max(status.pollTimeout, 10), 1000));
    }
  }

  async eraseAll({ onProgress = () => {} } = {}) {
    await this.makeIdle();
    // readDeviceInfo() may have selected an information group.  Restore the
    // flash selection explicitly before the erase command.
    await this.selectFlash();
    this.#log('info', 'Erasing application flash');
    await this.sendDownload(ERASE_APPLICATION, 'erase application flash');
    await this.#waitForSettled({ label: 'Erase', timeoutMs: 60000 });
    onProgress(1, 1);
  }

  async selectFlash() {
    await this.sendDownload(SELECT_FLASH, 'select flash');
  }

  async selectPage(page) {
    if (!Number.isInteger(page) || page < 0 || page > 0xffff) {
      throw new RangeError('Flash bank index must be a 16-bit unsigned integer.');
    }
    await this.sendDownload(
      Uint8Array.of(0x06, 0x03, 0x01, (page >> 8) & 0xff, page & 0xff),
      `select 64 KiB bank ${page}`,
    );
  }

  async #flashChunk(address, data) {
    if (address % BLOCK_HEADER_SIZE !== 0) {
      throw new RangeError('Flash block start must be 64-byte aligned.');
    }
    if (data.length === 0 || data.length > this.chunkSize) {
      throw new RangeError('Flash block length is outside the configured chunk size.');
    }
    const start = address & 0xffff;
    const end = start + data.length - 1;
    if (end > 0xffff) {
      throw new RangeError('Flash block must stay inside one 64 KiB bank.');
    }

    const message = new Uint8Array(BLOCK_HEADER_SIZE + data.length + SUFFIX_SIZE);
    message[0] = 0x01; // ld_prog_start
    message[1] = 0x00; // flash (not EEPROM)
    message[2] = (start >> 8) & 0xff;
    message[3] = start & 0xff;
    message[4] = (end >> 8) & 0xff;
    message[5] = end & 0xff;
    message.set(data, BLOCK_HEADER_SIZE);
    message.set(DFU_SUFFIX, BLOCK_HEADER_SIZE + data.length);

    await this.sendDownload(message, `write ${formatHex(address)} (${data.length} B)`);
    await this.#waitForSettled({ label: `Write ${formatHex(address)}`, timeoutMs: 20000 });
  }

  async program(image, start, end, { onProgress = () => {} } = {}) {
    validateRange(start, end);
    if (!(image instanceof Uint8Array) || image.length < end) {
      throw new TypeError('Firmware image does not cover the requested flash range.');
    }
    if (start % BLOCK_HEADER_SIZE !== 0) {
      throw new RangeError('Flash programming must start on a 64-byte boundary.');
    }

    await this.makeIdle();
    await this.selectFlash();

    let currentPage = -1;
    for (let address = start; address < end; ) {
      const page = address >>> 16;
      if (page !== currentPage) {
        await this.selectPage(page);
        currentPage = page;
      }
      const pageEnd = Math.min(end, (page + 1) << 16);
      const length = Math.min(this.chunkSize, pageEnd - address);
      await this.#flashChunk(address, image.subarray(address, address + length));
      address += length;
      onProgress(address - start, end - start);
    }
  }

  async readRange(start, end, { onChunk = () => {}, onProgress = () => {}, label = 'Read flash' } = {}) {
    validateRange(start, end);
    await this.makeIdle();
    await this.selectFlash();

    let currentPage = -1;
    for (let address = start; address < end; ) {
      const page = address >>> 16;
      if (page !== currentPage) {
        await this.selectPage(page);
        currentPage = page;
      }
      const pageEnd = Math.min(end, (page + 1) << 16);
      const length = Math.min(this.chunkSize, pageEnd - address);
      const pageStart = address & 0xffff;
      const pageLast = pageStart + length - 1;

      await this.sendDownload(
        Uint8Array.of(
          0x03,
          0x00,
          (pageStart >> 8) & 0xff,
          pageStart & 0xff,
          (pageLast >> 8) & 0xff,
          pageLast & 0xff,
        ),
        `request ${label.toLowerCase()} ${formatHex(address)}`,
      );
      const data = await this.sendUpload(length, `receive ${label.toLowerCase()} ${formatHex(address)}`);
      await onChunk(address, data);
      address += length;
      onProgress(address - start, end - start);
    }
  }

  async blankCheck(start, end, { onProgress = () => {} } = {}) {
    await this.readRange(start, end, {
      label: 'Blank check',
      onProgress,
      onChunk: (address, data) => {
        for (let i = 0; i < data.length; i += 1) {
          if (data[i] !== 0xff) {
            throw new DfuError(
              `Erase did not leave blank flash: ${formatHex(address + i)} is ` +
                `0x${data[i].toString(16).padStart(2, '0')}, expected 0xFF.`,
              { code: 'NOT_BLANK', address: address + i },
            );
          }
        }
      },
    });
  }

  async verify(image, start, end, { onProgress = () => {} } = {}) {
    if (!(image instanceof Uint8Array) || image.length < end) {
      throw new TypeError('Firmware image does not cover the requested flash range.');
    }
    await this.readRange(start, end, {
      label: 'Verification',
      onProgress,
      onChunk: (address, data) => {
        for (let i = 0; i < data.length; i += 1) {
          const expected = image[address + i];
          if (data[i] !== expected) {
            throw new DfuError(
              `Verification failed at ${formatHex(address + i)}: expected ` +
                `0x${expected.toString(16).padStart(2, '0')}, read ` +
                `0x${data[i].toString(16).padStart(2, '0')}.`,
              { code: 'VERIFY_MISMATCH', address: address + i },
            );
          }
        }
      },
    });
  }

  static isDisconnectError(error, depth = 0) {
    if (!error || depth > 4) return false;
    const name = error.name || '';
    const message = String(error.message || '');
    if (name === 'NotFoundError') return true;
    if (/disconnect|no device|device.*(?:gone|removed|unavailable)|not found/i.test(message)) {
      return true;
    }
    return AtmelDfu.isDisconnectError(error.cause, depth + 1);
  }

  async #startCommand(command, label) {
    try {
      await this.makeIdle();
    } catch (error) {
      if (AtmelDfu.isDisconnectError(error)) {
        return { started: false, committed: false, disconnected: true };
      }
      throw error;
    }

    try {
      await this.sendDownload(command, label);
    } catch (error) {
      if (AtmelDfu.isDisconnectError(error)) {
        return { started: false, committed: false, disconnected: true };
      }
      throw error;
    }

    // The second, zero-length DNLOAD is the DFU "commit" that makes the
    // bootloader execute the staged command.  A disconnect here is success:
    // the command was staged and the device has taken over the USB.
    try {
      await this.sendDownload(null, `${label} (commit)`);
      return { started: true, committed: true, disconnected: false };
    } catch (error) {
      if (AtmelDfu.isDisconnectError(error)) {
        return { started: true, committed: true, disconnected: true };
      }
      throw new DfuError(
        `${label} was staged but the bootloader did not acknowledge the commit command. ` +
          'Unplug and replug the Ducky to start it.',
        { code: 'START_NOT_ACKNOWLEDGED', cause: error instanceof Error ? error : undefined },
      );
    }
  }

  async startApplication() {
    this.#log('info', 'Starting application');
    return this.#startCommand(START_APPLICATION, 'start application');
  }

  async resetDevice() {
    this.#log('info', 'Resetting device');
    return this.#startCommand(RESET_DEVICE, 'reset device');
  }

  /**
   * Read the AT32UC3B bootloader's one-byte information fields.  This is
   * optional diagnostics; failure must not prevent flashing.
   */
  async readDeviceInfo() {
    const readByte = async (group, index, label) => {
      await this.sendDownload(
        Uint8Array.of(0x06, 0x03, 0x00, group),
        `select information group ${formatHex(group, 2)}`,
      );
      await this.sendDownload(
        Uint8Array.of(0x03, 0x00, 0x00, index, 0x00, index),
        `request ${label}`,
      );
      const data = await this.sendUpload(1, `read ${label}`);
      return data[0];
    };

    await this.makeIdle();
    try {
      return {
        bootloaderVersion: await readByte(0x04, 0x00, 'bootloader version'),
        bootId1: await readByte(0x04, 0x01, 'boot ID 1'),
        bootId2: await readByte(0x04, 0x02, 'boot ID 2'),
        manufacturer: await readByte(0x05, 0x00, 'manufacturer code'),
        family: await readByte(0x05, 0x01, 'family code'),
        productName: await readByte(0x05, 0x02, 'product name'),
        productRevision: await readByte(0x05, 0x03, 'product revision'),
      };
    } finally {
      try {
        await this.makeIdle();
      } catch {
        // Leave the original read error intact.
      }
    }
  }
}
