import test from 'node:test';
import assert from 'node:assert/strict';

import { findDfuInterface, openDucky, WebUsbDfuTransport } from '../src/usb.js';
import { AtmelDfu, DfuStallError } from '../src/atmel-dfu.js?v=20261201.2';

function statusView(state = 2, status = 0) {
  const view = new DataView(new ArrayBuffer(6));
  view.setUint8(0, status);
  view.setUint8(4, state);
  return view;
}

class MockUsbDevice {
  constructor() {
    this.calls = [];
    this.failNextIn = null;
    this.failNextOut = null;
  }

  async controlTransferOut(setup, data) {
    this.calls.push({ direction: 'out', setup: { ...setup }, length: data ? data.length : 0 });
    if (this.failNextOut) {
      const error = this.failNextOut;
      this.failNextOut = null;
      throw error;
    }
    return { status: 'ok', bytesWritten: data ? data.length : 0 };
  }

  async controlTransferIn(setup, length) {
    this.calls.push({ direction: 'in', setup: { ...setup }, length });
    if (this.failNextIn) {
      const error = this.failNextIn;
      this.failNextIn = null;
      throw error;
    }
    if (setup.request === 3) return { status: 'ok', data: statusView() };
    return { status: 'ok', data: new DataView(new ArrayBuffer(length)) };
  }

  async releaseInterface() {}
  async close() {}
}

test('WebUSB transport maps DFU requests to class/interface control transfers', async () => {
  const device = new MockUsbDevice();
  const transport = new WebUsbDfuTransport(device, 0);

  await transport.download(7, Uint8Array.of(1, 2, 3));
  await transport.download(8, null);
  const uploaded = await transport.upload(9, 4);
  await transport.clearStatus();
  await transport.abort();

  assert.equal(uploaded.length, 4);
  assert.deepEqual(device.calls, [
    {
      direction: 'out',
      setup: { requestType: 'class', recipient: 'interface', request: 1, value: 7, index: 0 },
      length: 3,
    },
    {
      direction: 'out',
      setup: { requestType: 'class', recipient: 'interface', request: 1, value: 8, index: 0 },
      length: 0,
    },
    {
      direction: 'in',
      setup: { requestType: 'class', recipient: 'interface', request: 2, value: 9, index: 0 },
      length: 4,
    },
    {
      direction: 'out',
      setup: { requestType: 'class', recipient: 'interface', request: 4, value: 0, index: 0 },
      length: 0,
    },
    {
      direction: 'out',
      setup: { requestType: 'class', recipient: 'interface', request: 6, value: 0, index: 0 },
      length: 0,
    },
  ]);
});

test('WebUSB transport parses GETSTATUS and copies its DataView', async () => {
  const device = new MockUsbDevice();
  const transport = new WebUsbDfuTransport(device, 0);
  const status = await transport.getStatus();
  assert.deepEqual(Array.from(status), [0, 0, 0, 0, 2, 0]);
  assert.equal(device.calls[0].setup.request, 3);
  assert.equal(device.calls[0].length, 6);
});

test('WebUSB transport reports a stall as DfuStallError', async () => {
  const device = new MockUsbDevice();
  device.controlTransferOut = async () => ({ status: 'stall', bytesWritten: 0 });
  const transport = new WebUsbDfuTransport(device, 0);
  await assert.rejects(() => transport.download(0, Uint8Array.of(1)), DfuStallError);
});

test('WebUSB transport rejects a short control OUT', async () => {
  const device = new MockUsbDevice();
  device.controlTransferOut = async () => ({ status: 'ok', bytesWritten: 0 });
  const transport = new WebUsbDfuTransport(device, 0);
  await assert.rejects(
    () => transport.download(0, Uint8Array.of(1, 2, 3)),
    (error) => error.code === 'SHORT_WRITE',
  );
});

test('AtmelDfu drives the WebUSB transport through a complete small flash', async () => {
  const device = new MockUsbDevice();
  const transport = new WebUsbDfuTransport(device, 0);
  const dfu = new AtmelDfu(transport);
  const image = new Uint8Array(0x40000).fill(0xff);
  image.fill(0x5a, 0x2000, 0x2400);

  await dfu.program(image, 0x2000, 0x2400);

  const writes = device.calls.filter((call) => call.direction === 'out' && call.setup.request === 1);
  assert.equal(writes.length, 3);
  assert.equal(writes[0].setup.value, 0);
  assert.equal(writes[1].setup.value, 1);
  assert.equal(writes[2].setup.value, 2);
  assert.equal(writes[2].length, 64 + 1024 + 16);
});

test('findDfuInterface accepts class FE / subclass 01 and rejects other interfaces', () => {
  const configuration = {
    interfaces: [
      { interfaceNumber: 0, alternates: [{ alternateSetting: 0, interfaceClass: 0xff, interfaceSubClass: 0xff }] },
      { interfaceNumber: 1, alternates: [{ alternateSetting: 0, interfaceClass: 0xfe, interfaceSubClass: 0x01, interfaceProtocol: 0x02 }] },
    ],
  };
  assert.equal(findDfuInterface(configuration).interfaceNumber, 1);
  assert.equal(findDfuInterface(configuration).alternateSetting, 0);
  assert.equal(findDfuInterface({ interfaces: [] }), null);
});
