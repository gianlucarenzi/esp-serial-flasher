# esp32-prog

`esp32-prog` is a standalone Linux command-line tool for flashing ESP chips. It uses the `libflasher.a` library built from this repository and requires no Python, no ESP-IDF, and no CMake.

## Build

From the repository root:

```bash
# Build library + tool
make tools

# With GPIO control via libgpiod (SBCs: Raspberry Pi, BeagleBone, …)
make tools LINUX_PORT_GPIO=1

# Install to /usr/local
sudo make install install-tools

# Custom prefix
sudo make install install-tools PREFIX=/usr
```

The binary is placed at `build_make/esp32-prog` (or `$(BUILDDIR)/esp32-prog` if `BUILDDIR` is overridden).

## Usage

```
esp32-prog [OPTIONS] <file.bin|file.elf>
esp32-prog [OPTIONS] <addr1:file1> [addr2:file2 ...]

Options:
  -p, --port <dev>     Serial device           (default: /dev/ttyACM0)
  -b, --baud <rate>    Initial baud rate        (default: 115200)
  -a, --address <hex>  BIN flash offset         (default: 0x0)
                       ELF app partition base   (default: 0x10000)
  -m, --mode <mode>    GPIO mode: dtr-rts | none  (default: dtr-rts)
  -n, --no-stub        Use ROM bootloader instead of stub
  -h, --help
```

Addresses are decimal or hexadecimal (with `0x` prefix).

The tool connects once, flashes all regions in order, verifies each region via MD5, and resets the target.

When connecting with stub (the default), the baud rate is raised to 460800 automatically for faster flashing (except for ESP8266).

## GPIO modes

| Mode      | Description |
| --------- | ----------- |
| `dtr-rts` | Auto-reset via DTR/RTS lines — standard USB-to-UART boards (CP2102, CH340, FT232). USB JTAG Serial (`/dev/ttyACM*`) is auto-detected and handled transparently within this mode. |
| `none`    | No automatic reset. Put the chip into download mode manually before running. |

## File formats

**`.bin`** — raw binary image. The flash offset is taken from `-a` (default `0x0`) or from the `addr:file` prefix.

**`.elf`** — ELF32 application. `PT_LOAD` segments are mapped to flash automatically:
- Segments with a physical address below `0x100000` are written at their `p_paddr` directly.
- DROM segments (mapped virtual address ≥ chip DROM base) are converted to a flash offset.
- Other segments (IRAM, DRAM, …) are skipped.

The `-a` option shifts the app partition base (default `0x10000`) when using a non-standard partition table.

## Examples

### PlatformIO — LilyGo T-Display-S3 (ESP32-S3, `/dev/ttyACM0`)

ESP32-S3 bootloader lives at flash offset `0x0`:

```bash
esp32-prog \
    0x0:.pio/build/<env>/bootloader.bin \
    0x8000:.pio/build/<env>/partitions.bin \
    0x10000:.pio/build/<env>/firmware.bin
```

### PlatformIO — classic ESP32 (e.g. NodeMCU, T-Display v1, `/dev/ttyUSB0`)

Classic ESP32 bootloader lives at `0x1000`:

```bash
esp32-prog -p /dev/ttyUSB0 \
    0x1000:.pio/build/<env>/bootloader.bin \
    0x8000:.pio/build/<env>/partitions.bin \
    0x10000:.pio/build/<env>/firmware.bin
```

### Single BIN at a specific address

```bash
esp32-prog -a 0x10000 app.bin
```

### ELF file (segments mapped automatically)

```bash
esp32-prog app.elf
```

### ROM bootloader only (no stub, slower)

```bash
esp32-prog -n -a 0x10000 app.bin
```

### Manual reset (no auto-reset circuit)

```bash
esp32-prog -p /dev/ttyUSB0 -m none \
    0x1000 bootloader.bin \
    0x8000 partitions.bin \
    0x10000 app.bin
```

Put the chip into download mode (hold BOOT, press RESET) before running.

## Permissions

Your user must be in the `dialout` group to access serial devices without `sudo`:

```bash
sudo usermod -aG dialout $USER   # logout and back in
```
