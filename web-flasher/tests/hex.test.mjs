import test from 'node:test';
import assert from 'node:assert/strict';

import {
  FirmwareError,
  FLASH_BASE,
  FLASH_END,
  FLASH_START,
  detectFormat,
  formatAddress,
  parseBinary,
  parseIntelHex,
  parseFirmware,
} from '../src/hex.js';

function record(type, address, data = []) {
  const bytes = [data.length, (address >> 8) & 0xff, address & 0xff, type, ...data];
  let sum = 0;
  for (const byte of bytes) sum = (sum + byte) & 0xff;
  bytes.push((0x100 - sum) & 0xff);
  return `:${bytes.map((byte) => byte.toString(16).padStart(2, '0')).join('')}`;
}

function hexFile({
  base = 0x8000,
  data = [
    [0x2000, [0xde, 0xad, 0xbe, 0xef]],
    [0x2100, [0x01, 0x02]],
  ],
  eof = true,
  start = null,
} = {}) {
  const lines = [];
  if (base != null) {
    lines.push(record(0x04, 0, [(base >> 8) & 0xff, base & 0xff]));
  }
  for (const [address, bytes] of data) lines.push(record(0x00, address, bytes));
  if (start != null) {
    lines.push(
      record(0x05, 0, [
        (start >>> 24) & 0xff,
        (start >>> 16) & 0xff,
        (start >>> 8) & 0xff,
        start & 0xff,
      ]),
    );
  }
  if (eof) lines.push(record(0x01, 0, []));
  return lines.join('\n');
}

test('parses an AVR32 extended-linear-address HEX image', () => {
  const firmware = parseIntelHex(hexFile());

  assert.equal(firmware.format, 'hex');
  assert.equal(firmware.records, 4);
  assert.equal(firmware.dataRecords, 2);
  assert.equal(firmware.dataBytes, 6);
  assert.equal(firmware.minAddress, 0x2000);
  assert.equal(firmware.maxAddress, 0x2101);
  assert.equal(firmware.programStart, FLASH_START);
  assert.equal(firmware.programEnd, 0x2102);
  assert.equal(firmware.rangeBytes, 0x102);
  assert.equal(firmware.image[0x2000], 0xde);
  assert.equal(firmware.image[0x2003], 0xef);
  assert.equal(firmware.image[0x2100], 0x01);
  assert.equal(firmware.image[0x2101], 0x02);
  assert.equal(firmware.image[0x2004], 0xff);
  assert.equal(firmware.eof, true);
});

test('masks the AVR32 flash base and accepts bare offsets', () => {
  const masked = parseIntelHex(hexFile({ base: 0x8000 }));
  const bare = parseIntelHex(hexFile({ base: null }));
  assert.deepEqual(Array.from(masked.image.subarray(0x2000, 0x2004)), [0xde, 0xad, 0xbe, 0xef]);
  assert.deepEqual(Array.from(bare.image.subarray(0x2000, 0x2004)), [0xde, 0xad, 0xbe, 0xef]);
});

test('accepts CRLF, lowercase records, and start-address records', () => {
  const text = hexFile({ start: 0x80002000 }).toLowerCase().replace(/\n/g, '\r\n');
  const firmware = parseIntelHex(text);
  assert.equal(firmware.startAddress, 0x80002000);
  assert.equal(firmware.image[0x2000], 0xde);
});

test('rejects a bad checksum with a line number', () => {
  const lines = hexFile().split('\n');
  const last = lines[lines.length - 1];
  lines[lines.length - 1] = last.slice(0, -2) + (last.endsWith('ff') ? '00' : 'ff');
  assert.throws(
    () => parseIntelHex(lines.join('\n')),
    (error) => error instanceof FirmwareError && error.code === 'HEX_BAD_CHECKSUM' && error.line === lines.length,
  );
});

test('rejects a missing EOF record', () => {
  assert.throws(
    () => parseIntelHex(hexFile({ eof: false })),
    (error) => error instanceof FirmwareError && error.code === 'HEX_MISSING_EOF',
  );
});

test('ignores bootloader bytes in a combined factory image', () => {
  const firmware = parseIntelHex(
    hexFile({
      data: [
        [0x1000, [0xaa, 0xbb]],
        [0x2000, [0x11, 0x22]],
      ],
    }),
  );
  assert.equal(firmware.ignoredBootloaderBytes, 2);
  assert.equal(firmware.dataBytes, 2);
  assert.equal(firmware.minAddress, 0x2000);
  assert.equal(firmware.image[0x2000], 0x11);
  assert.match(firmware.warnings.join(' '), /bootloader region were ignored/i);
});

test('handles a record that crosses the bootloader boundary', () => {
  const firmware = parseIntelHex(
    hexFile({
      data: [[0x1ff0, Array.from({ length: 32 }, (_, i) => i)]],
    }),
  );
  assert.equal(firmware.ignoredBootloaderBytes, 16);
  assert.equal(firmware.dataBytes, 16);
  assert.equal(firmware.image[0x2000], 16);
  assert.equal(firmware.image[0x200f], 31);
});

test('rejects bare low addresses but strips the AVR32 bootloader alias', () => {
  assert.throws(
    () => parseIntelHex(hexFile({ base: null, data: [[0x1000, [0x00]]] })),
    (error) => error instanceof FirmwareError && error.code === 'LOW_ADDRESS',
  );
  assert.throws(
    () => parseIntelHex(hexFile({ base: 0x8000, data: [[0x1000, [0x00]]] })),
    (error) => error instanceof FirmwareError && error.code === 'NO_APPLICATION_DATA',
  );
});

test('rejects data beyond the 256 KiB flash', () => {
  assert.throws(
    () => parseIntelHex(hexFile({ base: 0x8004, data: [[0x0000, [0x00]]] })),
    (error) => error instanceof FirmwareError && error.code === 'OUT_OF_RANGE',
  );
});

test('rejects conflicting overlapping records', () => {
  assert.throws(
    () =>
      parseIntelHex(
        hexFile({
          data: [
            [0x2000, [0x11, 0x22]],
            [0x2001, [0x33]],
          ],
        }),
      ),
    (error) => error instanceof FirmwareError && error.code === 'HEX_OVERLAP',
  );
});

test('allows identical duplicate records with a warning', () => {
  const firmware = parseIntelHex(
    hexFile({
      data: [
        [0x2000, [0x11, 0x22]],
        [0x2001, [0x22]],
      ],
    }),
  );
  assert.equal(firmware.dataBytes, 2);
  assert.match(firmware.warnings.join(' '), /duplicate byte/i);
});

test('rejects an unsupported record type', () => {
  const lines = hexFile().split('\n');
  lines.splice(1, 0, record(0x06, 0, []));
  assert.throws(
    () => parseIntelHex(lines.join('\n')),
    (error) => error instanceof FirmwareError && error.code === 'HEX_UNSUPPORTED_TYPE',
  );
});

test('parses extended-segment addressing', () => {
  const text = [
    record(0x02, 0, [0x20, 0x00]), // segment 0x2000 -> base 0x20000
    record(0x00, 0x0000, [0xaa, 0xbb]),
    record(0x01, 0, []),
  ].join('\n');
  const firmware = parseIntelHex(text);
  assert.equal(firmware.minAddress, 0x20000);
  assert.equal(firmware.image[0x20000], 0xaa);
});

test('parses raw binary at AVR32 and offset base addresses', () => {
  const bytes = Uint8Array.of(1, 2, 3, 4);
  const absolute = parseBinary(bytes, '0x80002000');
  const offset = parseBinary(bytes, 0x2000);
  assert.equal(absolute.programStart, FLASH_START);
  assert.equal(absolute.minAddress, 0x2000);
  assert.equal(absolute.maxAddress, 0x2003);
  assert.equal(absolute.programEnd, 0x2004);
  assert.deepEqual(Array.from(absolute.image.subarray(0x2000, 0x2004)), [1, 2, 3, 4]);
  assert.deepEqual(Array.from(offset.image.subarray(0x2000, 0x2004)), [1, 2, 3, 4]);
});

test('rejects binary images that do not fit or touch the bootloader', () => {
  assert.throws(
    () => parseBinary(Uint8Array.of(1), 0x1000),
    (error) => error instanceof FirmwareError && error.code === 'LOW_ADDRESS',
  );
  assert.throws(
    () => parseBinary(new Uint8Array(FLASH_END - 0x3000 + 1), 0x3000),
    (error) => error instanceof FirmwareError && error.code === 'OUT_OF_RANGE',
  );
  assert.throws(
    () => parseBinary(new Uint8Array(0), 0x80002000),
    (error) => error instanceof FirmwareError && error.code === 'BIN_EMPTY',
  );
});

test('accepts a combined binary and strips only the bootloader prefix', () => {
  const payload = Uint8Array.of(0xaa, 0xbb, 0xcc, 0xdd);
  const binary = Uint8Array.of(0x11, 0x22, ...payload);
  const firmware = parseBinary(binary, 0x80001ffe);
  assert.equal(firmware.ignoredBootloaderBytes, 2);
  assert.equal(firmware.dataBytes, 4);
  assert.equal(firmware.minAddress, 0x2000);
  assert.deepEqual(Array.from(firmware.image.subarray(0x2000, 0x2004)), [0xaa, 0xbb, 0xcc, 0xdd]);
  assert.match(firmware.warnings.join(' '), /bootloader region were ignored/i);
});

test('accepts a UTF-8 BOM and rejects data after EOF', () => {
  const withBom = `\uFEFF${hexFile()}`;
  assert.equal(parseIntelHex(withBom).image[0x2000], 0xde);
  assert.throws(
    () => parseIntelHex(`${hexFile()}\n${record(0, 0x2000, [0x00])}`),
    (error) => error instanceof FirmwareError && error.code === 'HEX_AFTER_EOF',
  );
});

test('rejects non-hex characters and excessive record counts', () => {
  const lines = hexFile().split('\n');
  lines[1] = `${lines[1][0]}G${lines[1].slice(2)}`;
  const bad = lines.join('\n');
  assert.throws(
    () => parseIntelHex(bad),
    (error) => error instanceof FirmwareError && error.code === 'HEX_BAD_CHARACTER',
  );
  assert.throws(
    () => parseIntelHex(hexFile(), { maxRecords: 1 }),
    (error) => error instanceof FirmwareError && error.code === 'HEX_TOO_MANY_RECORDS',
  );
});

test('rejects unsupported extensions and invalid UTF-8', () => {
  assert.throws(
    () => parseFirmware('notes.txt', Uint8Array.of(1, 2, 3)),
    (error) => error instanceof FirmwareError && error.code === 'UNSUPPORTED_FORMAT',
  );
  assert.throws(
    () => parseFirmware('bad.hex', Uint8Array.of(0xff, 0xfe)),
    (error) => error instanceof FirmwareError && error.code === 'HEX_NOT_TEXT',
  );
});

test('detects formats and routes parseFirmware', () => {
  const hexBytes = new TextEncoder().encode(hexFile());
  const binBytes = Uint8Array.of(0xaa, 0xbb);
  assert.equal(detectFormat('firmware.hex', hexBytes), 'hex');
  assert.equal(detectFormat('firmware.bin', binBytes), 'bin');
  assert.equal(parseFirmware('firmware.hex', hexBytes).image[0x2000], 0xde);
  assert.deepEqual(Array.from(parseFirmware('firmware.bin', binBytes, { baseAddress: 0x80002000 }).image.subarray(0x2000, 0x2002)), [0xaa, 0xbb]);
});

test('formats AVR32 addresses', () => {
  assert.equal(formatAddress(FLASH_BASE + 0x2000), '0x80002000');
  assert.equal(formatAddress(FLASH_END - 1), '0x0003FFFF');
});
