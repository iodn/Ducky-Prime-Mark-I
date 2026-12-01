import test from 'node:test';
import assert from 'node:assert/strict';

import {
  AtmelDfu,
  DFU_STATE,
  DFU_STATUS,
  DfuError,
  DfuStallError,
} from '../src/atmel-dfu.js';
import { FLASH_END } from '../src/hex.js';

const SUFFIX = [
  0x00, 0x00, 0x00, 0x00,
  0x10,
  0x44, 0x46, 0x55,
  0x01, 0x10,
  0xff, 0xff,
  0xff, 0xff,
  0xff, 0xff,
];

function statusPacket(status = DFU_STATUS.OK, state = DFU_STATE.DFU_IDLE, poll = 0) {
  return Uint8Array.of(
    status,
    poll & 0xff,
    (poll >> 8) & 0xff,
    (poll >> 16) & 0xff,
    state,
    0,
  );
}

class FakeTransport {
  constructor({ statuses = [], uploads = [] } = {}) {
    this.statuses = [...statuses];
    this.uploads = [...uploads];
    this.calls = [];
  }

  async download(block, data) {
    const copy = data ? Uint8Array.from(data) : null;
    this.calls.push({ kind: 'download', block, data: copy });
    return copy ? copy.length : 0;
  }

  async upload(block, length) {
    this.calls.push({ kind: 'upload', block, length });
    const next = this.uploads.shift();
    if (!next) return new Uint8Array(length).fill(0xff);
    if (next.length !== length) throw new Error(`upload fixture length ${next.length} != ${length}`);
    return Uint8Array.from(next);
  }

  async getStatus() {
    this.calls.push({ kind: 'status' });
    return this.statuses.length > 0 ? this.statuses.shift() : statusPacket();
  }

  async clearStatus() {
    this.calls.push({ kind: 'clearStatus' });
  }

  async abort() {
    this.calls.push({ kind: 'abort' });
  }

  downloads() {
    return this.calls.filter((call) => call.kind === 'download');
  }
}

function makeImage(start, end, value = 0xaa) {
  const image = new Uint8Array(FLASH_END).fill(0xff);
  image.fill(value, start, end);
  return image;
}

test('erase sends the Atmel erase-all command and waits for completion', async () => {
  const transport = new FakeTransport();
  const dfu = new AtmelDfu(transport);
  await dfu.eraseAll();

  const downloads = transport.downloads();
  assert.equal(downloads.length, 2);
  assert.deepEqual(Array.from(downloads[0].data), [0x06, 0x03, 0x00, 0x00]);
  assert.equal(downloads[0].block, 0);
  assert.deepEqual(Array.from(downloads[1].data), [0x04, 0x00, 0xff]);
  assert.equal(downloads[1].block, 1);
  assert.ok(transport.calls.some((call) => call.kind === 'status'));
});

test('program builds the exact AVR32 flash block header, payload, and suffix', async () => {
  const transport = new FakeTransport();
  const dfu = new AtmelDfu(transport);
  const image = makeImage(0x2000, 0x2400);

  await dfu.program(image, 0x2000, 0x2400);

  const downloads = transport.downloads();
  assert.equal(downloads.length, 3);
  assert.deepEqual(Array.from(downloads[0].data), [0x06, 0x03, 0x00, 0x00]);
  assert.deepEqual(Array.from(downloads[1].data), [0x06, 0x03, 0x01, 0x00, 0x00]);
  assert.deepEqual(downloads.map((call) => call.block), [0, 1, 2]);

  const message = downloads[2].data;
  assert.equal(message.length, 64 + 1024 + 16);
  assert.deepEqual(Array.from(message.subarray(0, 6)), [0x01, 0x00, 0x20, 0x00, 0x23, 0xff]);
  assert.deepEqual(Array.from(message.subarray(6, 64)), new Array(58).fill(0));
  assert.deepEqual(Array.from(message.subarray(64, 68)), [0xaa, 0xaa, 0xaa, 0xaa]);
  assert.deepEqual(Array.from(message.subarray(64 + 1024)), SUFFIX);
});

test('program switches 64 KiB banks and never crosses a bank boundary', async () => {
  const transport = new FakeTransport();
  const dfu = new AtmelDfu(transport);
  const image = makeImage(0x2000, 0x10400);

  await dfu.program(image, 0x2000, 0x10400);

  const downloads = transport.downloads();
  assert.deepEqual(Array.from(downloads[0].data), [0x06, 0x03, 0x00, 0x00]);
  const pageOne = downloads.find((call) => call.data && call.data[0] === 0x06 && call.data[1] === 0x03 && call.data[2] === 0x01 && call.data[3] === 0x00 && call.data[4] === 0x01);
  assert.ok(pageOne, 'select page 1');
  assert.deepEqual(Array.from(pageOne.data), [0x06, 0x03, 0x01, 0x00, 0x01]);

  const firstPageOneChunk = downloads.find(
    (call) => call.data && call.data[0] === 0x01 && call.data[2] === 0x00 && call.data[3] === 0x00 && call.data[4] === 0x03 && call.data[5] === 0xff,
  );
  assert.ok(firstPageOneChunk, 'first chunk at 0x10000');
  assert.equal(firstPageOneChunk.data.length, 64 + 1024 + 16);

  const lastChunk = downloads[downloads.length - 1];
  assert.equal(lastChunk.data[2], 0x00);
  assert.equal(lastChunk.data[3], 0x00);
  assert.equal(lastChunk.data[4], 0x03);
  assert.equal(lastChunk.data[5], 0xff);
  assert.equal(lastChunk.data.length, 64 + 0x400 + 16);
});

test('read range sends the read command and receives a 1 KiB page', async () => {
  const payload = new Uint8Array(1024).fill(0x55);
  const transport = new FakeTransport({ uploads: [payload] });
  const dfu = new AtmelDfu(transport);
  const chunks = [];

  await dfu.readRange(0x2000, 0x2400, { onChunk: (address, data) => chunks.push([address, data]) });

  const downloads = transport.downloads();
  assert.deepEqual(Array.from(downloads[0].data), [0x06, 0x03, 0x00, 0x00]);
  assert.deepEqual(Array.from(downloads[1].data), [0x06, 0x03, 0x01, 0x00, 0x00]);
  assert.deepEqual(Array.from(downloads[2].data), [0x03, 0x00, 0x20, 0x00, 0x23, 0xff]);
  const upload = transport.calls.find((call) => call.kind === 'upload');
  assert.equal(upload.length, 1024);
  assert.equal(chunks.length, 1);
  assert.equal(chunks[0][0], 0x2000);
  assert.equal(chunks[0][1][0], 0x55);
});

test('blank check accepts all-0xFF and rejects programmed bytes', async () => {
  const blankTransport = new FakeTransport({ uploads: [new Uint8Array(1024).fill(0xff)] });
  const blankDfu = new AtmelDfu(blankTransport);
  await blankDfu.blankCheck(0x2000, 0x2400);

  const dirtyTransport = new FakeTransport({
    uploads: [Uint8Array.of(0xff, 0xff, 0x00, ...new Array(1021).fill(0xff))],
  });
  const dirtyDfu = new AtmelDfu(dirtyTransport);
  await assert.rejects(
    () => dirtyDfu.blankCheck(0x2000, 0x2400),
    (error) => error instanceof DfuError && error.code === 'NOT_BLANK' && error.address === 0x2002,
  );
});

test('verify compares the read-back image and reports the first mismatch', async () => {
  const image = makeImage(0x2000, 0x2100);
  const goodTransport = new FakeTransport({ uploads: [image.subarray(0x2000, 0x2100)] });
  const goodDfu = new AtmelDfu(goodTransport);
  await goodDfu.verify(image, 0x2000, 0x2100);

  const bad = Uint8Array.from(image.subarray(0x2000, 0x2100));
  bad[3] = 0x00;
  const badTransport = new FakeTransport({ uploads: [bad] });
  const badDfu = new AtmelDfu(badTransport);
  await assert.rejects(
    () => badDfu.verify(image, 0x2000, 0x2100),
    (error) => error instanceof DfuError && error.code === 'VERIFY_MISMATCH' && error.address === 0x2003,
  );
});

test('start application stages the command and sends the zero-length commit', async () => {
  const transport = new FakeTransport();
  const dfu = new AtmelDfu(transport);
  const result = await dfu.startApplication();

  assert.equal(result.started, true);
  assert.equal(result.committed, true);
  assert.equal(result.disconnected, false);
  const downloads = transport.downloads();
  assert.equal(downloads.length, 2);
  assert.deepEqual(Array.from(downloads[0].data), [0x04, 0x03, 0x01, 0x00, 0x00]);
  assert.equal(downloads[1].data, null);
});

test('a disconnect during start is treated as success', async () => {
  const transport = new FakeTransport();
  transport.download = async function download(block, data) {
    this.calls.push({ kind: 'download', block, data: data ? Uint8Array.from(data) : null });
    if (data == null) throw Object.assign(new Error('The device was disconnected.'), { name: 'NetworkError' });
    return data.length;
  };
  const dfu = new AtmelDfu(transport);
  const result = await dfu.startApplication();
  assert.equal(result.started, true);
  assert.equal(result.committed, true);
  assert.equal(result.disconnected, true);
});

test('makeIdle clears an error state and aborts upload-idle', async () => {
  const errorTransport = new FakeTransport({
    statuses: [statusPacket(DFU_STATUS.ERR_PROG, DFU_STATE.ERROR)],
  });
  const errorDfu = new AtmelDfu(errorTransport);
  await errorDfu.makeIdle();
  assert.ok(errorTransport.calls.some((call) => call.kind === 'clearStatus'));

  const uploadTransport = new FakeTransport({
    statuses: [statusPacket(DFU_STATUS.OK, DFU_STATE.UPLOAD_IDLE)],
  });
  const uploadDfu = new AtmelDfu(uploadTransport);
  await uploadDfu.makeIdle();
  assert.ok(uploadTransport.calls.some((call) => call.kind === 'abort'));
});

test('polling waits through dfuDNBUSY and then accepts dfuIDLE', async () => {
  const transport = new FakeTransport({
    statuses: [
      statusPacket(),
      statusPacket(DFU_STATUS.OK, DFU_STATE.DOWNLOAD_BUSY, 1),
      statusPacket(),
    ],
  });
  const dfu = new AtmelDfu(transport);
  await dfu.eraseAll();
  assert.ok(transport.calls.filter((call) => call.kind === 'status').length >= 3);
});

test('device information reads the seven one-byte fields', async () => {
  const transport = new FakeTransport({
    uploads: [2, 0, 0, 0x58, 0x20, 2, 3].map((value) => Uint8Array.of(value)),
  });
  const dfu = new AtmelDfu(transport);
  const info = await dfu.readDeviceInfo();

  assert.deepEqual(info, {
    bootloaderVersion: 2,
    bootId1: 0,
    bootId2: 0,
    manufacturer: 0x58,
    family: 0x20,
    productName: 2,
    productRevision: 3,
  });
  assert.equal(transport.calls.filter((call) => call.kind === 'upload').length, 7);
});

test('disconnect detection follows wrapped causes', () => {
  const wrapped = new DfuError('start application (commit) failed', {
    cause: Object.assign(new Error('The device was disconnected.'), { name: 'NetworkError' }),
  });
  assert.equal(AtmelDfu.isDisconnectError(wrapped), true);
  assert.equal(AtmelDfu.isDisconnectError(new DfuStallError('stall')), false);
});

test('an invalid program range fails before touching USB', async () => {
  const transport = new FakeTransport();
  const dfu = new AtmelDfu(transport);
  await assert.rejects(() => dfu.program(new Uint8Array(FLASH_END), 0x1000, 0x2000), RangeError);
  assert.equal(transport.calls.length, 0);
});

test('chunk sizes above the proven 1 KiB cap are rejected', () => {
  assert.throws(() => new AtmelDfu(new FakeTransport(), { chunkSize: 0x800 }), RangeError);
  assert.doesNotThrow(() => new AtmelDfu(new FakeTransport(), { chunkSize: 0x400 }));
});

test('a short final block uses the exact header and suffix length', async () => {
  const transport = new FakeTransport();
  const dfu = new AtmelDfu(transport);
  const image = makeImage(0x2000, 0x2010);

  await dfu.program(image, 0x2000, 0x2010);
  const chunk = transport.downloads().find((call) => call.data && call.data.length > 16);
  assert.ok(chunk);
  assert.equal(chunk.data.length, 64 + 16 + 16);
  assert.deepEqual(Array.from(chunk.data.subarray(0, 6)), [0x01, 0x00, 0x20, 0x00, 0x20, 0x0f]);
  assert.deepEqual(Array.from(chunk.data.subarray(64 + 16)), SUFFIX);
});

test('read range crosses a 64 KiB bank with a page-relative read command', async () => {
  const image = new Uint8Array(FLASH_END).fill(0xff);
  image.fill(0x33, 0x1ff00, 0x20100);
  class BankReadTransport extends FakeTransport {
    constructor() { super(); this.page = 0; this.read = null; this.image = image; }
    async download(block, data) {
      this.calls.push({ kind: 'download', block, data: data ? Uint8Array.from(data) : null });
      if (data && data.length === 5 && data[0] === 0x06 && data[1] === 0x03 && data[2] === 0x01) {
        this.page = (data[3] << 8) | data[4];
      }
      if (data && data.length === 6 && data[0] === 0x03) {
        const start = (data[2] << 8) | data[3];
        const end = (data[4] << 8) | data[5];
        this.read = { start, length: end - start + 1 };
      }
      return data ? data.length : 0;
    }
    async upload(block, length) {
      this.calls.push({ kind: 'upload', block, length });
      const base = (this.page << 16) + this.read.start;
      return this.image.slice(base, base + length);
    }
  }
  const transport = new BankReadTransport();
  const dfu = new AtmelDfu(transport);
  const chunks = [];
  await dfu.readRange(0x1ff00, 0x20100, { onChunk: (address, data) => chunks.push([address, data]) });

  const pageSelects = transport.downloads().filter((call) => call.data && call.data.length === 5 && call.data[0] === 0x06);
  assert.deepEqual(pageSelects.map((call) => Array.from(call.data)), [
    [0x06, 0x03, 0x01, 0x00, 0x01],
    [0x06, 0x03, 0x01, 0x00, 0x02],
  ]);
  const reads = transport.downloads().filter((call) => call.data && call.data.length === 6 && call.data[0] === 0x03);
  assert.deepEqual(reads.map((call) => Array.from(call.data)), [
    [0x03, 0x00, 0xff, 0x00, 0xff, 0xff],
    [0x03, 0x00, 0x00, 0x00, 0x00, 0xff],
  ]);
  assert.equal(chunks.length, 2);
  assert.equal(chunks[0][0], 0x1ff00);
  assert.equal(chunks[1][0], 0x20000);
  assert.equal(chunks[1][1][0], 0x33);
});

test('the 16-bit transaction counter wraps after 0xFFFF', async () => {
  const transport = new FakeTransport();
  const dfu = new AtmelDfu(transport);
  dfu.transaction = 0xffff;
  await dfu.eraseAll();
  assert.deepEqual(transport.downloads().map((call) => call.block), [0xffff, 0x0000]);
});

test('makeIdle retries after a transient GETSTATUS failure', async () => {
  const transport = new FakeTransport();
  let first = true;
  transport.getStatus = async function getStatus() {
    this.calls.push({ kind: 'status' });
    if (first) {
      first = false;
      throw new Error('temporary stall');
    }
    return statusPacket();
  };
  const dfu = new AtmelDfu(transport);
  await dfu.makeIdle();
  assert.ok(transport.calls.some((call) => call.kind === 'clearStatus'));
  assert.ok(transport.calls.some((call) => call.kind === 'abort'));
});

test('a disconnect before the start command is not reported as started', async () => {
  const transport = new FakeTransport();
  transport.getStatus = async () => {
    throw Object.assign(new Error('The device was disconnected.'), { name: 'NetworkError' });
  };
  const dfu = new AtmelDfu(transport);
  const result = await dfu.startApplication();
  assert.equal(result.started, false);
  assert.equal(result.committed, false);
  assert.equal(result.disconnected, true);
});
