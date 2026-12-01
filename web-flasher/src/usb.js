/*
 * WebUSB transport for the AT32UC3B DFU bootloader.
 *
 * Only interface class 0xFE / subclass 0x01 (Application Specific / DFU) is
 * claimed.  The browser's chooser is filtered to the Ducky's bootloader
 * VID/PID; no other USB device is offered to the page.
 */

import {
  DfuError,
  DfuStallError,
  DFU_REQUEST,
  USB_PID,
  USB_VID,
} from './atmel-dfu.js?v=20261201.2';

export const DFU_DEVICE_FILTER = Object.freeze({ vendorId: USB_VID, productId: USB_PID });
const USB_CLASS_APP_SPECIFIC = 0xfe;
const DFU_SUBCLASS = 0x01;
const DFU_PROTOCOL = 0x02;

export function isWebUsbAvailable() {
  return typeof navigator !== 'undefined' && navigator.usb != null;
}

export function isSecureContextForUsb() {
  return typeof window !== 'undefined' && window.isSecureContext === true;
}

export async function getAuthorizedDuckies() {
  if (!isWebUsbAvailable()) return [];
  try {
    const devices = await navigator.usb.getDevices();
    return devices.filter((device) => device.vendorId === USB_VID && device.productId === USB_PID);
  } catch {
    return [];
  }
}

export async function requestDuckyDevice() {
  if (!isWebUsbAvailable()) {
    throw new DfuError('WebUSB is not available in this browser.', { code: 'WEBUSB_UNAVAILABLE' });
  }
  try {
    return await navigator.usb.requestDevice({ filters: [DFU_DEVICE_FILTER] });
  } catch (error) {
    if (error && error.name === 'NotFoundError') {
      throw new DfuError('No Ducky DFU device was selected.', {
        code: 'USER_CANCELLED',
        cause: error,
      });
    }
    throw new DfuError(`Could not open the USB device chooser: ${error.message}`, {
      code: 'USB_CHOOSER',
      cause: error,
    });
  }
}

function summarizeInterfaces(configuration) {
  if (!configuration || !Array.isArray(configuration.interfaces)) return 'configuration=null';
  const parts = configuration.interfaces.map((iface) => {
    const alternates = Array.isArray(iface.alternates) ? iface.alternates : [iface.alternate];
    return `#${iface.interfaceNumber}:` + alternates
      .filter(Boolean)
      .map((alt) => `alt${alt.alternateSetting}/class${alt.interfaceClass}/sub${alt.interfaceSubClass}/proto${alt.interfaceProtocol}`)
      .join('|');
  });
  return `configuration=${configuration.configurationValue}; ${parts.join(', ')}`;
}

export function findDfuInterface(configuration) {
  if (!configuration || !Array.isArray(configuration.interfaces)) return null;
  let fallback = null;
  for (const iface of configuration.interfaces) {
    const alternates = Array.isArray(iface.alternates) ? iface.alternates : [iface.alternate];
    for (const alternate of alternates) {
      if (!alternate) continue;
      if (
        alternate.interfaceClass !== USB_CLASS_APP_SPECIFIC ||
        alternate.interfaceSubClass !== DFU_SUBCLASS
      ) {
        continue;
      }
      const match = {
        interfaceObject: iface,
        interfaceNumber: iface.interfaceNumber,
        alternateSetting: alternate.alternateSetting,
        interfaceProtocol: alternate.interfaceProtocol,
      };
      if (alternate.interfaceProtocol === DFU_PROTOCOL) return match;
      if (!fallback) fallback = match;
    }
  }
  return fallback;
}

export class WebUsbDfuTransport {
  constructor(device, interfaceNumber) {
    if (!device) throw new TypeError('A WebUSB device is required.');
    if (!Number.isInteger(interfaceNumber)) throw new TypeError('A DFU interface number is required.');
    this.device = device;
    this.interfaceNumber = interfaceNumber;
  }

  #setup(request, value) {
    return {
      requestType: 'class',
      recipient: 'interface',
      request,
      value,
      index: this.interfaceNumber,
    };
  }

  #wrap(error, context) {
    if (error instanceof DfuError) return error;
    return new DfuError(`${context} failed: ${error.message}`, {
      code: 'USB_TRANSFER',
      cause: error instanceof Error ? error : undefined,
    });
  }

  async download(block, data) {
    const setup = this.#setup(DFU_REQUEST.DNLOAD, block);
    let result;
    try {
      result = data
        ? await this.device.controlTransferOut(setup, data)
        : await this.device.controlTransferOut(setup);
    } catch (error) {
      throw this.#wrap(error, 'DFU_DNLOAD');
    }
    if (result.status === 'stall') {
      throw new DfuStallError('The bootloader stalled DFU_DNLOAD.', { code: 'DNLOAD_STALL' });
    }
    if (result.status !== 'ok') {
      throw new DfuError(`DFU_DNLOAD ended with USB status "${result.status}".`, {
        code: 'USB_TRANSFER_STATUS',
      });
    }
    const expected = data ? data.length : 0;
    if (result.bytesWritten !== expected) {
      throw new DfuError(
        `DFU_DNLOAD wrote ${result.bytesWritten} of ${expected} bytes; the transfer was truncated.`,
        { code: 'SHORT_WRITE' },
      );
    }
    return result.bytesWritten;
  }

  async upload(block, length) {
    const setup = this.#setup(DFU_REQUEST.UPLOAD, block);
    let result;
    try {
      result = await this.device.controlTransferIn(setup, length);
    } catch (error) {
      throw this.#wrap(error, 'DFU_UPLOAD');
    }
    if (result.status === 'stall') {
      throw new DfuStallError('The bootloader stalled DFU_UPLOAD.', { code: 'UPLOAD_STALL' });
    }
    if (result.status !== 'ok' || !result.data) {
      throw new DfuError(`DFU_UPLOAD ended with USB status "${result.status}".`, {
        code: 'USB_TRANSFER_STATUS',
      });
    }
    const view = result.data;
    const out = new Uint8Array(view.byteLength);
    out.set(new Uint8Array(view.buffer, view.byteOffset, view.byteLength));
    return out;
  }

  async getStatus() {
    let result;
    try {
      result = await this.device.controlTransferIn(
        this.#setup(DFU_REQUEST.GETSTATUS, 0),
        6,
      );
    } catch (error) {
      throw this.#wrap(error, 'DFU_GETSTATUS');
    }
    if (result.status === 'stall') {
      throw new DfuStallError('The bootloader stalled DFU_GETSTATUS.', { code: 'STATUS_STALL' });
    }
    if (result.status !== 'ok' || !result.data || result.data.byteLength !== 6) {
      throw new DfuError('DFU_GETSTATUS returned an incomplete status packet.', {
        code: 'BAD_STATUS_PACKET',
      });
    }
    const view = result.data;
    const out = new Uint8Array(6);
    out.set(new Uint8Array(view.buffer, view.byteOffset, view.byteLength));
    return out;
  }

  async clearStatus() {
    let result;
    try {
      result = await this.device.controlTransferOut(this.#setup(DFU_REQUEST.CLRSTATUS, 0));
    } catch (error) {
      throw this.#wrap(error, 'DFU_CLRSTATUS');
    }
    if (result.status !== 'ok') {
      throw new DfuError(`DFU_CLRSTATUS ended with USB status "${result.status}".`, {
        code: 'USB_TRANSFER_STATUS',
      });
    }
  }

  async abort() {
    let result;
    try {
      result = await this.device.controlTransferOut(this.#setup(DFU_REQUEST.ABORT, 0));
    } catch (error) {
      throw this.#wrap(error, 'DFU_ABORT');
    }
    if (result.status !== 'ok') {
      throw new DfuError(`DFU_ABORT ended with USB status "${result.status}".`, {
        code: 'USB_TRANSFER_STATUS',
      });
    }
  }

  isConnected() {
    return this.device.opened === true;
  }

  async close() {
    const errors = [];
    try {
      await this.device.releaseInterface(this.interfaceNumber);
    } catch (error) {
      errors.push(error);
    }
    try {
      await this.device.close();
    } catch (error) {
      errors.push(error);
    }
    return errors;
  }
}

async function safeString(getter) {
  try {
    const value = await getter();
    return typeof value === 'string' && value.length > 0 ? value : '';
  } catch {
    return '';
  }
}

export async function openDucky(device) {
  if (!device) throw new DfuError('No USB device was selected.', { code: 'NO_DEVICE' });
  if (device.vendorId !== USB_VID || device.productId !== USB_PID) {
    throw new DfuError(
      `Unexpected USB device ${device.vendorId.toString(16).padStart(4, '0')}:` +
        `${device.productId.toString(16).padStart(4, '0')}; expected 03eb:2ff6.`,
      { code: 'WRONG_DEVICE' },
    );
  }

  try {
    if (!device.opened) await device.open();
    if (!device.configuration) await device.selectConfiguration(1);
    // Some Chrome/Linux combinations expose the configured device one task
    // later. Give the configuration a moment to materialise before deciding
    // that the DFU interface is absent.
    if (!device.configuration) {
      await new Promise((resolve) => setTimeout(resolve, 50));
    }
  } catch (error) {
    if (error?.name === 'InvalidStateError' || /already open|already claimed/i.test(error?.message || '')) {
      throw new DfuError(
        'The Ducky is already open in another tab or application. Close it there and reconnect.',
        { code: 'USB_ALREADY_OPEN', cause: error },
      );
    }
    throw new DfuError(
      `Could not open the Ducky DFU device: ${error.message}. ` +
        'Close dfu-programmer, QMK Toolbox, or any other application that may be using it.',
      { code: 'USB_OPEN', cause: error },
    );
  }

  const descriptorSummary = summarizeInterfaces(device.configuration);
  let match = findDfuInterface(device.configuration);
  let descriptorFallback = false;
  let iface = match?.interfaceObject;

  if (!match) {
    const interfaces = device.configuration?.interfaces;
    // The AT32UC3B factory bootloader has exactly one interface, interface 0.
    // If a browser hides the class fields but still exposes the interface
    // list, use that interface rather than failing the connection.
    if (Array.isArray(interfaces) && interfaces.length === 1) {
      const only = interfaces[0];
      const alternate = only.alternate ?? only.alternates?.[0];
      match = {
        interfaceObject: only,
        interfaceNumber: only.interfaceNumber,
        alternateSetting: alternate?.alternateSetting ?? 0,
        interfaceProtocol: alternate?.interfaceProtocol,
      };
      iface = only;
      descriptorFallback = true;
    } else if (!Array.isArray(interfaces) || interfaces.length === 0) {
      // Descriptor parsing produced no interfaces. The target is known by
      // VID/PID and the reference reset applet uses interface 0.
      match = { interfaceObject: null, interfaceNumber: 0, alternateSetting: 0, interfaceProtocol: null };
      descriptorFallback = true;
    }
  }

  if (!match) {
    throw new DfuError(
      `The device did not expose a recognizable DFU interface (${descriptorSummary}). ` +
        'Make sure it is in DFU mode; if it is, reconnect it and try again.',
      { code: 'NO_DFU_INTERFACE', details: descriptorSummary },
    );
  }

  try {
    if (!iface?.claimed) await device.claimInterface(match.interfaceNumber);
    const currentAlt = iface?.alternate?.alternateSetting;
    if (iface && currentAlt !== match.alternateSetting) {
      await device.selectAlternateInterface(match.interfaceNumber, match.alternateSetting);
    }
  } catch (error) {
    try {
      await device.close();
    } catch {
      // The device may already be gone.
    }
    throw new DfuError(
      `Could not claim the DFU interface: ${error.message}. ` +
        'Close any other tool using the Ducky and reconnect it in DFU mode.',
      { code: 'USB_CLAIM', cause: error },
    );
  }

  const [manufacturerName, productName, serialNumber] = await Promise.all([
    safeString(() => device.manufacturerName),
    safeString(() => device.productName),
    safeString(() => device.serialNumber),
  ]);

  return {
    transport: new WebUsbDfuTransport(device, match.interfaceNumber),
    interfaceNumber: match.interfaceNumber,
    interfaceProtocol: match.interfaceProtocol,
    descriptorFallback,
    descriptorSummary,
    manufacturerName,
    productName,
    serialNumber,
  };
}
