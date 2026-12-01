/*
 * Intel HEX / raw binary firmware parser for the AT32UC3B1256.
 *
 * This module is deliberately pure: it never touches USB and never trusts
 * the input file.  The parser maps AVR32 program-memory addresses into the
 * 256 KiB flash image and refuses anything that could reach the protected
 * 8 KiB DFU bootloader.
 */

export const FLASH_BASE = 0x80000000;
export const FLASH_START = 0x2000;
export const FLASH_END = 0x40000;
export const BOOTLOADER_SIZE = FLASH_START;
export const MAX_IMAGE_BYTES = FLASH_END - FLASH_START;

export class FirmwareError extends Error {
  constructor(message, { code = 'FIRMWARE_INVALID', line = null, address = null, cause = null } = {}) {
    super(message, cause ? { cause } : undefined);
    this.name = 'FirmwareError';
    this.code = code;
    this.line = line;
    this.address = address;
  }
}

export function formatHex(value, width = 8) {
  if (!Number.isFinite(value)) return 'Not available';
  return `0x${(value >>> 0).toString(16).toUpperCase().padStart(width, '0')}`;
}

export function formatAddress(value) {
  return formatHex(value, 8);
}

export function formatBytes(value) {
  if (!Number.isFinite(value) || value < 0) return 'Not available';
  if (value < 1024) return `${value} B`;
  if (value < 1024 * 1024) return `${(value / 1024).toFixed(1)} KiB`;
  return `${(value / (1024 * 1024)).toFixed(2)} MiB`;
}

function nibble(charCode) {
  if (charCode >= 0x30 && charCode <= 0x39) return charCode - 0x30;
  if (charCode >= 0x41 && charCode <= 0x46) return charCode - 0x41 + 10;
  if (charCode >= 0x61 && charCode <= 0x66) return charCode - 0x61 + 10;
  return -1;
}

function parseLineBytes(body, lineNumber) {
  if (body.length % 2 !== 0) {
    throw new FirmwareError('Intel HEX line has an odd number of hex characters.', {
      code: 'HEX_ODD_LENGTH',
      line: lineNumber,
    });
  }
  const out = new Uint8Array(body.length / 2);
  for (let i = 0; i < out.length; i += 1) {
    const high = nibble(body.charCodeAt(i * 2));
    const low = nibble(body.charCodeAt(i * 2 + 1));
    if (high < 0 || low < 0) {
      throw new FirmwareError('Intel HEX line contains a non-hex character.', {
        code: 'HEX_BAD_CHARACTER',
        line: lineNumber,
      });
    }
    out[i] = (high << 4) | low;
  }
  return out;
}

function checksumIsValid(bytes) {
  let sum = 0;
  for (const byte of bytes) sum = (sum + byte) & 0xff;
  return sum === 0;
}

/*
 * Parse an Intel HEX file into a full 256 KiB flash image.
 *
 * The AVR32 flash is addressed at 0x80000000 in program memory; the HEX file
 * usually carries an extended-linear-address record of 0x8000 and 16-bit
 * offsets.  Masking bit 31 (the same operation dfu-programmer performs)
 * turns those addresses into the offsets used by the bootloader.
 */
export function parseIntelHex(text, options = {}) {
  if (typeof text !== 'string') {
    throw new FirmwareError('Firmware file is not text.', { code: 'HEX_NOT_TEXT' });
  }
  if (options.maxRecords != null && (!Number.isInteger(options.maxRecords) || options.maxRecords < 1)) {
    throw new TypeError('maxRecords must be a positive integer');
  }

  const source = text.replace(/^﻿/, '').replace(/\r\n?/g, '\n');
  const lines = source.split('\n');
  const image = new Uint8Array(FLASH_END).fill(0xff);
  const used = new Uint8Array(FLASH_END);
  const warnings = [];

  let baseAddress = 0;
  let eof = false;
  let eofLine = null;
  let records = 0;
  let dataRecords = 0;
  let dataBytes = 0;
  let duplicateBytes = 0;
  let ignoredBootloaderBytes = 0;
  let startAddress = null;
  let minAddress = Infinity;
  let maxAddress = -1;

  for (let index = 0; index < lines.length; index += 1) {
    const lineNumber = index + 1;
    const line = lines[index].trim();
    if (line === '') continue;

    if (eof) {
      throw new FirmwareError('Data found after the Intel HEX EOF record.', {
        code: 'HEX_AFTER_EOF',
        line: lineNumber,
      });
    }
    if (!line.startsWith(':')) {
      throw new FirmwareError('Intel HEX record must start with ":".', {
        code: 'HEX_BAD_RECORD',
        line: lineNumber,
      });
    }

    const bytes = parseLineBytes(line.slice(1), lineNumber);
    if (bytes.length < 5) {
      throw new FirmwareError('Intel HEX record is too short to contain a checksum.', {
        code: 'HEX_TRUNCATED',
        line: lineNumber,
      });
    }

    const count = bytes[0];
    if (bytes.length !== count + 5) {
      throw new FirmwareError(
        `Intel HEX length mismatch: record declares ${count} data bytes but contains ${bytes.length - 5}.`,
        { code: 'HEX_LENGTH_MISMATCH', line: lineNumber },
      );
    }
    if (!checksumIsValid(bytes)) {
      throw new FirmwareError('Intel HEX checksum is invalid.', {
        code: 'HEX_BAD_CHECKSUM',
        line: lineNumber,
      });
    }

    const address = (bytes[1] << 8) | bytes[2];
    const type = bytes[3];
    const data = bytes.subarray(4, 4 + count);
    records += 1;

    if (options.maxRecords != null && records > options.maxRecords) {
      throw new FirmwareError(`Firmware contains more than ${options.maxRecords} records.`, {
        code: 'HEX_TOO_MANY_RECORDS',
        line: lineNumber,
      });
    }

    switch (type) {
      case 0x00: {
        dataRecords += 1;
        for (let i = 0; i < count; i += 1) {
          const sum = baseAddress + address + i;
          if (sum > 0xffffffff) {
            throw new FirmwareError('Intel HEX address overflows 32 bits.', {
              code: 'HEX_ADDRESS_OVERFLOW',
              line: lineNumber,
            });
          }
          const absolute = sum >>> 0;
          const offset = absolute & 0x7fffffff;

          if (offset < FLASH_START) {
            // Factory images use the AVR32 alias 0x80000000 for the whole
            // image, including the protected bootloader.  Strip those bytes
            // but fail closed for bare low addresses, which usually mean the
            // file is for a different layout and must not be shifted.
            if (absolute < FLASH_BASE) {
              throw new FirmwareError(
                `Data at ${formatAddress(absolute)} uses a bare address below the application ` +
                  'base. Use AVR32 addresses (0x8000xxxx) for a combined factory image, or an ' +
                  'application-only image starting at 0x2000.',
                { code: 'LOW_ADDRESS', line: lineNumber, address: absolute },
              );
            }
            ignoredBootloaderBytes += 1;
            continue;
          }
          if (offset >= FLASH_END) {
            throw new FirmwareError(
              `Data at ${formatAddress(absolute)} is outside the 256 KiB AT32UC3B1256 flash.`,
              { code: 'OUT_OF_RANGE', line: lineNumber, address: absolute },
            );
          }

          const value = data[i];
          if (used[offset]) {
            if (image[offset] !== value) {
              throw new FirmwareError(
                `Conflicting data at ${formatAddress(offset)}: ` +
                  `0x${image[offset].toString(16).padStart(2, '0')} and ` +
                  `0x${value.toString(16).padStart(2, '0')}.`,
                { code: 'HEX_OVERLAP', line: lineNumber, address: offset },
              );
            }
            duplicateBytes += 1;
            continue;
          }

          used[offset] = 1;
          image[offset] = value;
          dataBytes += 1;
          if (offset < minAddress) minAddress = offset;
          if (offset > maxAddress) maxAddress = offset;
        }
        break;
      }

      case 0x01: {
        if (count !== 0 || address !== 0) {
          throw new FirmwareError('Intel HEX EOF record must have zero length and address.', {
            code: 'HEX_BAD_EOF',
            line: lineNumber,
          });
        }
        eof = true;
        eofLine = lineNumber;
        break;
      }

      case 0x02: {
        if (count !== 2 || address !== 0) {
          throw new FirmwareError('Intel HEX extended-segment record is malformed.', {
            code: 'HEX_BAD_SEGMENT',
            line: lineNumber,
          });
        }
        baseAddress = (((data[0] << 8) | data[1]) << 4) >>> 0;
        break;
      }

      case 0x04: {
        if (count !== 2 || address !== 0) {
          throw new FirmwareError('Intel HEX extended-linear-address record is malformed.', {
            code: 'HEX_BAD_LINEAR',
            line: lineNumber,
          });
        }
        baseAddress = (((data[0] << 8) | data[1]) << 16) >>> 0;
        break;
      }

      case 0x03: {
        if (count !== 4 || address !== 0) {
          throw new FirmwareError('Intel HEX start-segment record is malformed.', {
            code: 'HEX_BAD_START',
            line: lineNumber,
          });
        }
        // Ignored for flashing; the bootloader always starts the application
        // area at 0x80002000.
        break;
      }

      case 0x05: {
        if (count !== 4 || address !== 0) {
          throw new FirmwareError('Intel HEX start-linear-address record is malformed.', {
            code: 'HEX_BAD_START',
            line: lineNumber,
          });
        }
        startAddress = (((data[0] << 24) | (data[1] << 16) | (data[2] << 8) | data[3]) >>> 0);
        break;
      }

      default:
        throw new FirmwareError(`Unsupported Intel HEX record type ${formatHex(type, 2)}.`, {
          code: 'HEX_UNSUPPORTED_TYPE',
          line: lineNumber,
        });
    }
  }

  if (!eof) {
    throw new FirmwareError('Intel HEX file is missing its EOF record (:00000001FF).', {
      code: 'HEX_MISSING_EOF',
      line: eofLine,
    });
  }
  if (dataBytes === 0) {
    throw new FirmwareError(
      'Firmware file contains no application data after the protected bootloader region.',
      { code: 'NO_APPLICATION_DATA' },
    );
  }

  if (ignoredBootloaderBytes > 0) {
    warnings.push(
      `${ignoredBootloaderBytes} byte${ignoredBootloaderBytes === 1 ? '' : 's'} in the protected ` +
        `bootloader region ${ignoredBootloaderBytes === 1 ? 'was' : 'were'} ignored and will not be written.`,
    );
  }

  if (duplicateBytes > 0) {
    warnings.push(`${duplicateBytes} duplicate byte${duplicateBytes === 1 ? '' : 's'} matched and were ignored.`);
  }

  if (startAddress != null) {
    const startOffset = startAddress & 0x7fffffff;
    if (startOffset < FLASH_START || startOffset >= FLASH_END) {
      warnings.push(
        `Reset vector ${formatAddress(startAddress)} is outside the application area; ` +
          'the bootloader start command will still use 0x80002000.',
      );
    }
  }

  const programEnd = maxAddress + 1;
  return {
    format: 'hex',
    image,
    used,
    records,
    dataRecords,
    dataBytes,
    ignoredBootloaderBytes,
    minAddress,
    maxAddress,
    programStart: FLASH_START,
    programEnd,
    rangeBytes: programEnd - FLASH_START,
    startAddress,
    eof: true,
    warnings,
  };
}

/*
 * Parse a raw binary image.  baseAddress may be an AVR32 address
 * (0x80002000) or a flash offset (0x2000); both normalize to 0x2000.
 */
export function parseBinary(bytes, baseAddress = FLASH_BASE + FLASH_START) {
  const data = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  if (data.length === 0) {
    throw new FirmwareError('Binary firmware file is empty.', { code: 'BIN_EMPTY' });
  }

  let base = baseAddress;
  if (typeof base === 'string') {
    const cleaned = base.trim().replace(/^0x/i, '');
    if (!/^[0-9a-f]+$/i.test(cleaned)) {
      throw new FirmwareError('Base address must be hexadecimal.', { code: 'BIN_BAD_BASE' });
    }
    base = Number.parseInt(cleaned, 16);
  }
  if (!Number.isSafeInteger(base) || base < 0 || base > 0xffffffff) {
    throw new FirmwareError('Base address is not a valid 32-bit address.', {
      code: 'BIN_BAD_BASE',
    });
  }

  let offset = (base & 0x7fffffff) >>> 0;
  let payload = data;
  let ignoredBootloaderBytes = 0;

  if (offset < FLASH_START) {
    if (base < FLASH_BASE) {
      throw new FirmwareError(
        'Binary base is a bare address below the application base. Use 0x80000000 for a ' +
          'combined AVR32 image, or 0x2000 for an application-only image.',
        { code: 'LOW_ADDRESS', address: base },
      );
    }
    const skip = FLASH_START - offset;
    if (skip >= data.length) {
      throw new FirmwareError(
        'Binary file contains no application data after the protected bootloader region.',
        { code: 'NO_APPLICATION_DATA', address: base },
      );
    }
    ignoredBootloaderBytes = skip;
    payload = data.subarray(skip);
    offset = FLASH_START;
  }
  if (offset + payload.length > FLASH_END) {
    throw new FirmwareError(
      `Binary image ${formatHex(offset)} to ${formatHex(offset + payload.length - 1)} ` +
        'does not fit in the 256 KiB AT32UC3B1256 flash.',
      { code: 'OUT_OF_RANGE', address: base },
    );
  }

  const image = new Uint8Array(FLASH_END).fill(0xff);
  const used = new Uint8Array(FLASH_END);
  image.set(payload, offset);
  used.fill(1, offset, offset + payload.length);

  const warnings = [];
  if (ignoredBootloaderBytes > 0) {
    warnings.push(
      `${ignoredBootloaderBytes} byte${ignoredBootloaderBytes === 1 ? '' : 's'} in the protected ` +
        `bootloader region ${ignoredBootloaderBytes === 1 ? 'was' : 'were'} ignored and will not be written.`,
    );
  }

  const maxAddress = offset + payload.length - 1;
  const programEnd = maxAddress + 1;
  return {
    format: 'bin',
    image,
    used,
    records: 1,
    dataRecords: 1,
    dataBytes: payload.length,
    ignoredBootloaderBytes,
    minAddress: offset,
    maxAddress,
    programStart: FLASH_START,
    programEnd,
    rangeBytes: programEnd - FLASH_START,
    startAddress: FLASH_BASE + offset,
    eof: true,
    warnings,
  };
}

export function detectFormat(filename, bytes) {
  const name = String(filename || '').toLowerCase();
  if (name.endsWith('.bin') || name.endsWith('.img') || name.endsWith('.fw')) return 'bin';
  if (name.endsWith('.hex') || name.endsWith('.ihex')) return 'hex';
  if (bytes && bytes.length > 0 && bytes[0] === 0x3a) return 'hex';
  return null;
}

export function parseFirmware(filename, arrayBuffer, options = {}) {
  const bytes = arrayBuffer instanceof Uint8Array ? arrayBuffer : new Uint8Array(arrayBuffer);
  const format = detectFormat(filename, bytes);
  if (format === 'bin') {
    return withFileInfo(parseBinary(bytes, options.baseAddress), filename, bytes.length);
  }
  if (format === 'hex') {
    let text;
    try {
      text = new TextDecoder('utf-8', { fatal: true }).decode(bytes);
    } catch (error) {
      throw new FirmwareError('Intel HEX file is not valid UTF-8/ASCII text.', {
        code: 'HEX_NOT_TEXT',
        cause: error,
      });
    }
    return withFileInfo(parseIntelHex(text, options), filename, bytes.length);
  }
  throw new FirmwareError('Unsupported firmware format. Choose an Intel HEX (.hex) or raw binary (.bin) file.', {
    code: 'UNSUPPORTED_FORMAT',
  });
}

function withFileInfo(firmware, filename, fileBytes) {
  firmware.filename = String(filename || '');
  firmware.fileBytes = fileBytes;
  return firmware;
}
