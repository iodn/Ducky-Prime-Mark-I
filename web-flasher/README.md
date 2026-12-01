# DuckyPrime Web Flasher

A static, dependency-free WebUSB flasher for the **USB Rubber Ducky MK I**
(AT32UC3B1256, 256 KiB flash) and its `03eb:2ff6` DFU bootloader.

Chrome or Edge talks to the bootloader directly and performs the same
application-flash sequence used by `dfu-programmer`:

1. Erase application flash.
2. Blank-check the range that will be written.
3. Write 1 KiB blocks into the correct 64 KiB bank.
4. Read the image back and compare every byte.
5. Start the application.

Firmware never leaves the browser. There is no backend, upload endpoint, or
analytics call.

## Requirements

- Chrome or Edge (WebUSB is not implemented by Firefox or Safari).
- A secure context: `https://` or `http://localhost`.
- The Ducky in DFU mode: unplug it, hold the button, plug it back in. The
  operating system should show `03eb:2ff6` (Atmel AT32UC3B DFU bootloader).
- Close `dfu-programmer`, QMK Toolbox, FLIP, or any other program that may
  have claimed the DFU interface.

## Run locally

From this directory:

```sh
python3 -m http.server 8000 --bind 127.0.0.1
```

Open <http://localhost:8000> in Chrome or Edge.

Opening `index.html` with `file://` does not work: WebUSB requires a secure
context and Chrome blocks ES modules from `file://`.

## Use

1. Put the Ducky in DFU mode, then click **Connect Ducky**. The browser's
   chooser is filtered to `03eb:2ff6`.
2. Choose an Intel HEX (`.hex`) or raw binary (`.bin`) image. A `.bin` needs
   its load address; `0x80002000` and `0x2000` both mean the start of the
   application area.
3. The flasher validates the image before touching USB:
   - bytes below `0x80002000` (the protected bootloader) are ignored with a
     warning and are never written; some factory images include the whole
     8 KiB bootloader, and those images remain flashable;
   - a file with no application bytes after `0x80002000` is rejected;
   - addresses at or above `0x80040000` (past the 256 KiB flash) are rejected;
   - Intel HEX checksums, record lengths, and overlapping data are checked.
4. Click **Flash Ducky**, review the summary, tick the confirmation, and
   confirm. Do not unplug the Ducky until the operation finishes.
5. The Ducky should reboot as a USB keyboard. If it stays in DFU mode,
   unplug it and plug it back in.

The `Reset device` action sends the bootloader's reset command from DFU mode.
It is useful if a previous start command was not acknowledged, but it is not
a substitute for a successful flash.

If Chrome reports that it cannot find the DFU interface, hard-reload the page,
unplug/reconnect the Ducky in DFU mode, and try again. For this single-interface
AT32UC3B bootloader the flasher can fall back to interface 0 if Chrome hides the
DFU class fields.

## Linux permissions

If Chrome can see the device but cannot open or claim it, install the
provided udev rule:

```sh
sudo cp udev/99-duckyprime-dfu.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules
sudo udevadm trigger
```

Unplug and reconnect the Ducky afterwards. The rule grants the active desktop
session access (`TAG+="uaccess"`); it does not make the device world-writable.

## Windows

Chrome's WebUSB implementation uses WinUSB on Windows. If the DFU device is
bound to a different driver, install a WinUSB-compatible driver for
`03eb:2ff6` with [Zadig](https://zadig.akeo.ie/) (select the device, choose
WinUSB, install). Do not use a filter driver that hides the device from
Chrome.

## macOS

No extra driver is normally required. Close any application that has already
claimed the DFU interface.

## Deploying

The directory is a static site. Deploy `index.html`, `assets/`, and `src/`
together to any HTTPS host (GitHub Pages, Cloudflare Pages, Netlify, an
internal web server). The page must be served from HTTPS or `localhost` for
WebUSB.

For GitHub Pages, keep the file layout intact; `.nojekyll` is included so
`assets/` and `src/` are served as-is.

## Scope

- The flasher only writes the application region. The protected bootloader at
  `0x80000000` to `0x80001FFF` is ignored if a combined factory image contains
  it, and those bytes are never sent to the device.
- The application area is `0x80002000` to `0x8003FFFF` (248 KiB).
- The image is validated before the erase command. If validation fails, the
  Ducky is untouched.
- The erase is followed by a blank check; the write is followed by a full
  read-back verification when **Verify** is on (default).
- A failed write leaves the Ducky in DFU mode. Reconnect it and retry.
- This tool targets the 256 KiB AT32UC3B1256 in the MK I. USB ID `03eb:2ff6`
  is shared by several AT32UC3B variants, so do not use this page for a
  different chip or for a Rubber Ducky MK II (AT32UC3B1512, 512 KiB, different
  flash layout). Nothing here reads or writes the EEPROM, fuses, security bit,
  or bootloader.
- Firmware images are unreviewed input. Only flash firmware you trust; a
  firmware image runs with full control of the Ducky.

## Testing

No dependencies are required:

```sh
npm test
# or: node --test tests/
```

The suite covers:

- Intel HEX checksums, record types, extended linear/segment addressing,
  overlapping data, combined-image bootloader handling, out-of-range rejection, CRLF and lowercase
  input, and missing EOF records.
- Raw binary base-address normalization and range checks.
- The exact Atmel FLIP v2 command framing: erase, 64-byte header, payload,
  16-byte DFU suffix, bank selection, read/upload verification, start command,
  status polling, and error recovery.

A hardware flash is not part of the automated suite; the protocol layer is
tested against a fake transport and the framing is cross-checked against
`dfu-programmer`'s AVR32 implementation.

## Protocol notes

The AT32UC3B factory bootloader speaks USB DFU 1.1 with Atmel-specific
`DFU_DNLOAD` payloads (FLIP v2). This implementation mirrors
`dfu-programmer`'s AVR32 path:

| Step | Direction | Payload |
| --- | --- | --- |
| Select flash | OUT | `06 03 00 00` |
| Erase all | OUT | `04 00 FF` |
| Select 64 KiB bank | OUT | `06 03 01 hi lo` |
| Write block | OUT | 64-byte header, data, 16-byte DFU suffix |
| Read block | OUT then IN | `03 00 start_hi start_lo end_hi end_lo`, then 1 KiB upload |
| Start application | OUT | `04 03 01 00 00`, then a zero-length DNLOAD |
| Reset | OUT | `04 03 00`, then a zero-length DNLOAD |

The flash space is selected before the erase command as well as before
programming and reading, so a preceding information-group read cannot leave
the bootloader pointing at the wrong space.

The 64-byte header begins with `01 00`, a 16-bit start offset and a 16-bit
inclusive end offset. The suffix is `CRC=0, length=16, "DFU", bcdDFU=0x0110,
VID/PID/release=0xFFFF`. Blocks never cross a 64 KiB bank and are capped at
1 KiB, matching `dfu-programmer`'s proven transfer size even though the
bootloader advertises a larger `wTransferSize`.

The implementation increments the 16-bit DFU block number for every
`DFU_DNLOAD` and `DFU_UPLOAD`, as `dfu-programmer` does.

## File layout

```
web-flasher/
├── index.html              # UI
├── assets/
│   └── styles.css          # tokens and layout
├── src/
│   ├── app.js              # UI state machine
│   ├── atmel-dfu.js        # FLIP v2 / DFU driver
│   ├── hex.js              # Intel HEX and binary parser
│   └── usb.js              # WebUSB transport and interface claim
├── tests/                  # node:test suites
├── udev/                   # Linux access rule
├── package.json
└── README.md
```

## References

- [`dfu-programmer`](https://github.com/dfu-programmer/dfu-programmer), the
  working host implementation for AVR32 UC3 DFU.
- [Atmel AVR32 UC3 DFU bootloader documentation](https://www.microchip.com/).
- [Hak5 DFU reset page](https://shop.hak5.org/pages/dfu-reset), whose WebUSB
  applet only sends the reset command; it does not contain firmware.

## License

Part of the DuckyPrime repository and distributed under the repository's
GNU General Public License v3.0. See `../LICENSE`.
