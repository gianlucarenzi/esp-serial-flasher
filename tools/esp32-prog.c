/*
 * SPDX-FileCopyrightText: 2020-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * esp32-prog — command-line utility to flash ESP chips via esp-serial-flasher.
 *
 * Two calling conventions (single connection for both):
 *
 *   Single file:
 *     esp32-prog [OPTIONS] firmware.bin        BIN at --address (default 0x0)
 *     esp32-prog [OPTIONS] firmware.elf        ELF segments mapped automatically
 *
 *   Multiple files (one connection, faster for full flash):
 *     esp32-prog [OPTIONS] 0x0:bootloader.bin 0x8000:partitions.bin 0x10000:firmware.bin
 *
 * ELF flash-address resolution (single-file mode only):
 *   · p_paddr < 0x100000          → used directly as flash offset
 *   · p_paddr in chip DROM range  → p_paddr - drom_base + --address (default 0x10000)
 *   · otherwise                   → skipped (RAM segment)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <inttypes.h>
#include <getopt.h>
#include <sys/param.h>
#include <elf.h>

#include "esp_loader.h"
#include "linux_port.h"

_Static_assert(ESP_MAX_CHIP == 11,
               "drom_base_table must be updated when new chips are added");

/* ── defaults ─────────────────────────────────────────────────────────── */
#define DEFAULT_PORT        "/dev/ttyACM0"
#define DEFAULT_BAUD        115200U
#define HIGHER_BAUD         460800U
#define FLASH_BLOCK_SIZE    1024U
#define MAX_FLASH_ENTRIES   32

#ifndef EM_XTENSA
#define EM_XTENSA  94
#endif
#ifndef EM_RISCV
#define EM_RISCV   243
#endif

/* ── per-chip DROM base (for ELF address mapping) ──────────────────────── */
static const uint32_t drom_base_table[ESP_MAX_CHIP] = {
    [ESP8266_CHIP]  = 0x40200000U,
    [ESP32_CHIP]    = 0x3F400000U,
    [ESP32S2_CHIP]  = 0x3F000000U,
    [ESP32C3_CHIP]  = 0x3C000000U,
    [ESP32S3_CHIP]  = 0x3C000000U,
    [ESP32C2_CHIP]  = 0x3C000000U,
    [ESP32C5_CHIP]  = 0x3C000000U,
    [ESP32H2_CHIP]  = 0x3C000000U,
    [ESP32C6_CHIP]  = 0x3C000000U,
    [ESP32P4_CHIP]  = 0x3C000000U,
    [ESP32C61_CHIP] = 0x3C000000U,
};

/* ── helpers ─────────────────────────────────────────────────────────── */
static const char *err_str(esp_loader_error_t e)
{
    static const char *t[] = {
        "SUCCESS", "FAIL", "TIMEOUT", "IMAGE_SIZE", "INVALID_MD5",
        "INVALID_PARAM", "INVALID_TARGET", "UNSUPPORTED_CHIP",
        "UNSUPPORTED_FUNC", "INVALID_RESPONSE"
    };
    return (e < (esp_loader_error_t)(sizeof(t) / sizeof(*t))) ? t[e] : "?";
}

static const char *chip_str(target_chip_t c)
{
    static const char *n[] = {
        "ESP8266", "ESP32", "ESP32-S2", "ESP32-C3", "ESP32-S3",
        "ESP32-C2", "ESP32-C5", "ESP32-H2", "ESP32-C6", "ESP32-P4", "ESP32-C61"
    };
    return (c < ESP_MAX_CHIP) ? n[c] : "unknown";
}

/* ── flash one contiguous region ─────────────────────────────────────── */
static int flash_region(esp_loader_t *loader,
                        const uint8_t *data, uint32_t size, uint32_t addr)
{
    static uint8_t block[FLASH_BLOCK_SIZE];

    esp_loader_flash_cfg_t cfg = {
        .offset     = addr,
        .image_size = size,
        .block_size = sizeof(block),
    };

    printf("  Erasing...\n");
    esp_loader_error_t err = esp_loader_flash_start(loader, &cfg);
    if (err != ESP_LOADER_SUCCESS) {
        fprintf(stderr, "  Flash start failed: %s\n", err_str(err));
        return -1;
    }

    uint32_t remaining = size;
    const uint8_t *p   = data;
    uint32_t written   = 0;

    while (remaining > 0) {
        uint32_t chunk = (remaining < sizeof(block)) ? remaining : (uint32_t)sizeof(block);
        memcpy(block, p, chunk);

        err = esp_loader_flash_write(loader, &cfg, block, chunk);
        if (err != ESP_LOADER_SUCCESS) {
            fprintf(stderr, "\n  Write failed: %s\n", err_str(err));
            return -1;
        }

        p         += chunk;
        written   += chunk;
        remaining -= chunk;
        printf("\r  Writing: %3" PRIu32 "%%", written * 100U / size);
        fflush(stdout);
    }
    printf("\n");

    err = esp_loader_flash_finish(loader, &cfg);
    if (err == ESP_LOADER_ERROR_INVALID_MD5) {
        fprintf(stderr, "  MD5 verification failed!\n");
        return -1;
    }
    if (err != ESP_LOADER_SUCCESS) {
        fprintf(stderr, "  Flash finish failed: %s\n", err_str(err));
        return -1;
    }
    printf("  Verified OK\n");
    return 0;
}

/* ── ELF flash (single-file mode) ────────────────────────────────────── */
static int flash_elf(esp_loader_t *loader,
                     const uint8_t *data, size_t file_size,
                     uint32_t app_partition_offset)
{
    if (file_size < sizeof(Elf32_Ehdr)) {
        fprintf(stderr, "ELF: file too small\n");
        return -1;
    }

    const Elf32_Ehdr *ehdr = (const Elf32_Ehdr *)data;

    if (ehdr->e_ident[EI_CLASS] != ELFCLASS32) {
        fprintf(stderr, "ELF: only 32-bit ELF supported (ESP chips are 32-bit)\n");
        return -1;
    }
    if (ehdr->e_machine != (Elf32_Half)EM_XTENSA &&
        ehdr->e_machine != (Elf32_Half)EM_RISCV) {
        fprintf(stderr, "Warning: ELF machine 0x%x not Xtensa/RISC-V\n", ehdr->e_machine);
    }
    if (ehdr->e_phnum == 0) {
        fprintf(stderr, "ELF: no program headers\n");
        return -1;
    }

    size_t phdr_end = (size_t)ehdr->e_phoff + (size_t)ehdr->e_phnum * sizeof(Elf32_Phdr);
    if (phdr_end > file_size) {
        fprintf(stderr, "ELF: program header table out of bounds\n");
        return -1;
    }

    target_chip_t chip      = esp_loader_get_target(loader);
    uint32_t      drom_base = (chip < ESP_MAX_CHIP) ? drom_base_table[chip] : 0x3C000000U;

    printf("ELF: %d headers | %s | DROM base 0x%08" PRIx32
           " | app offset 0x%08" PRIx32 "\n",
           ehdr->e_phnum, chip_str(chip), drom_base, app_partition_offset);

    const Elf32_Phdr *phdr = (const Elf32_Phdr *)(data + ehdr->e_phoff);
    int flashed = 0;

    for (int i = 0; i < ehdr->e_phnum; i++) {
        if (phdr[i].p_type != PT_LOAD || phdr[i].p_filesz == 0) {
            continue;
        }
        if ((size_t)phdr[i].p_offset + phdr[i].p_filesz > file_size) {
            fprintf(stderr, "ELF segment %d out of bounds, skipping\n", i);
            continue;
        }

        uint32_t paddr = phdr[i].p_paddr;
        uint32_t flash_addr;

        if (paddr < 0x100000U) {
            flash_addr = paddr;
        } else if (paddr >= drom_base && paddr < drom_base + (16U * 1024U * 1024U)) {
            flash_addr = (paddr - drom_base) + app_partition_offset;
        } else {
            printf("  Seg %d paddr=0x%08" PRIx32 " — RAM, skipping\n", i, paddr);
            continue;
        }

        printf("  Seg %d: 0x%08" PRIx32 " → flash 0x%08" PRIx32
               " (%" PRIu32 " B)\n", i, paddr, flash_addr, phdr[i].p_filesz);

        if (flash_region(loader, data + phdr[i].p_offset,
                         phdr[i].p_filesz, flash_addr) != 0) {
            return -1;
        }
        flashed++;
    }

    if (flashed == 0) {
        fprintf(stderr,
                "ELF: no flash segments found.\n"
                "  Use .bin files with explicit addresses instead:\n"
                "    esp32-prog 0x0:bootloader.bin 0x8000:partitions.bin"
                " 0x10000:firmware.bin\n");
        return -1;
    }

    printf("ELF: flashed %d segment(s)\n", flashed);
    return 0;
}

/* ── connect & speed-up ──────────────────────────────────────────────── */
static int do_connect(esp_loader_t *loader, bool use_stub,
                      uint32_t baud, uint32_t high_baud)
{
    esp_loader_connect_args_t args = ESP_LOADER_CONNECT_DEFAULT();
    esp_loader_error_t err;

    if (use_stub) {
        err = esp_loader_connect_with_stub(loader, &args);
    } else {
        err = esp_loader_connect(loader, &args);
    }

    if (err != ESP_LOADER_SUCCESS) {
        fprintf(stderr, "Connection failed: %s\n", err_str(err));
        if (err == ESP_LOADER_ERROR_TIMEOUT) {
            fprintf(stderr, "  Check wiring / bootloader mode.\n");
        }
        return -1;
    }

    printf("Connected: %s  (%s)\n",
           chip_str(esp_loader_get_target(loader)),
           use_stub ? "stub" : "ROM");

    if (high_baud != baud && esp_loader_get_target(loader) != ESP8266_CHIP) {
        if (use_stub) {
            err = esp_loader_change_transmission_rate_stub(loader, baud, high_baud);
        } else {
            err = esp_loader_change_transmission_rate(loader, high_baud);
        }
        if (err == ESP_LOADER_SUCCESS) {
            printf("Speed: %" PRIu32 " baud\n", high_baud);
        } else if (err != ESP_LOADER_ERROR_UNSUPPORTED_FUNC) {
            fprintf(stderr, "Warning: baud rate change failed: %s\n", err_str(err));
        }
    }

    return 0;
}

/* ── file I/O ────────────────────────────────────────────────────────── */
static uint8_t *read_file(const char *path, size_t *out_size)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    rewind(f);
    if (len <= 0) {
        fprintf(stderr, "%s: empty or unreadable\n", path);
        fclose(f);
        return NULL;
    }
    uint8_t *buf = malloc((size_t)len);
    if (!buf) {
        fprintf(stderr, "Out of memory\n");
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (size_t)len, f) != (size_t)len) {
        fprintf(stderr, "%s: read error\n", path);
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_size = (size_t)len;
    return buf;
}

/* ── usage ───────────────────────────────────────────────────────────── */
static void usage(const char *prog)
{
    fprintf(stderr,
            "Usage:\n"
            "  %s [OPTIONS] <file.bin|file.elf>          single file\n"
            "  %s [OPTIONS] <addr:file> [addr:file ...]  multiple files, one connection\n"
            "\n"
            "Options:\n"
            "  -p, --port <dev>     Serial device           (default: %s)\n"
            "  -b, --baud <rate>    Initial baud rate        (default: %u)\n"
            "  -a, --address <hex>  BIN flash offset         (default: 0x0)\n"
            "                       ELF app partition base   (default: 0x10000)\n"
            "  -m, --mode <mode>    GPIO mode: dtr-rts | none  (default: dtr-rts)\n"
            "  -n, --no-stub        Use ROM bootloader instead of stub\n"
            "  -h, --help\n"
            "\n"
            "Examples:\n"
            "  # PlatformIO — LilyGo T-Display-S3 (ESP32-S3, /dev/ttyACM0)\n"
            "  %s 0x0:.pio/build/<env>/bootloader.bin \\\n"
            "      0x8000:.pio/build/<env>/partitions.bin \\\n"
            "      0x10000:.pio/build/<env>/firmware.bin\n"
            "\n"
            "  # PlatformIO — classic ESP32 (e.g. T-Display v1, /dev/ttyUSB0)\n"
            "  %s -p /dev/ttyUSB0 \\\n"
            "      0x1000:.pio/build/<env>/bootloader.bin \\\n"
            "      0x8000:.pio/build/<env>/partitions.bin \\\n"
            "      0x10000:.pio/build/<env>/firmware.bin\n"
            "\n"
            "  # Single BIN file at a specific address\n"
            "  %s -a 0x10000 app.bin\n"
            "\n"
            "  # ELF file (segments mapped automatically)\n"
            "  %s -a 0x10000 app.elf\n"
            "\n"
            "  # Custom port, ROM bootloader (no stub)\n"
            "  %s -p /dev/ttyUSB0 -n -a 0x0 bootloader.bin\n",
            prog, prog, DEFAULT_PORT, DEFAULT_BAUD,
            prog, prog, prog, prog, prog);
}

/* ── main ────────────────────────────────────────────────────────────── */
int main(int argc, char *argv[])
{
    const char       *port      = DEFAULT_PORT;
    uint32_t          baud      = DEFAULT_BAUD;
    uint32_t          address   = 0;
    bool              addr_set  = false;
    bool              use_stub  = true;
    linux_gpio_mode_t gpio_mode = LINUX_GPIO_DTR_RTS;

    static const struct option long_opts[] = {
        { "port",    required_argument, NULL, 'p' },
        { "baud",    required_argument, NULL, 'b' },
        { "address", required_argument, NULL, 'a' },
        { "mode",    required_argument, NULL, 'm' },
        { "no-stub", no_argument,       NULL, 'n' },
        { "help",    no_argument,       NULL, 'h' },
        { NULL, 0, NULL, 0 }
    };

    int opt;
    while ((opt = getopt_long(argc, argv, "p:b:a:m:nh", long_opts, NULL)) != -1) {
        switch (opt) {
        case 'p': port = optarg; break;
        case 'b':
            baud = (uint32_t)strtoul(optarg, NULL, 10);
            if (!baud) { fprintf(stderr, "Invalid baud: %s\n", optarg); return 1; }
            break;
        case 'a':
            address  = (uint32_t)strtoul(optarg, NULL, 0);
            addr_set = true;
            break;
        case 'm':
            if (strcmp(optarg, "dtr-rts") == 0)      gpio_mode = LINUX_GPIO_DTR_RTS;
            else if (strcmp(optarg, "none") == 0)     gpio_mode = LINUX_GPIO_NONE;
            else { fprintf(stderr, "Unknown mode '%s'\n", optarg); return 1; }
            break;
        case 'n': use_stub = false; break;
        case 'h': usage(argv[0]); return 0;
        default:  usage(argv[0]); return 1;
        }
    }

    int n_args = argc - optind;
    if (n_args == 0) {
        fprintf(stderr, "Error: firmware file required.\n\n");
        usage(argv[0]);
        return 1;
    }

    /* ── detect mode: multi (addr:file ...) vs single (file) ── */
    bool multi_mode = false;
    for (int i = optind; i < argc; i++) {
        if (strchr(argv[i], ':')) { multi_mode = true; break; }
    }
    if (n_args > 1 && !multi_mode) {
        fprintf(stderr, "Error: multiple files require addr:file syntax.\n\n");
        usage(argv[0]);
        return 1;
    }

    /* ── parse & pre-load all files (fail before connecting) ── */
    typedef struct { uint32_t addr; uint8_t *data; uint32_t size; const char *path; } entry_t;

    if (n_args > MAX_FLASH_ENTRIES) {
        fprintf(stderr, "Error: too many entries (max %d)\n", MAX_FLASH_ENTRIES);
        return 1;
    }

    entry_t entries[MAX_FLASH_ENTRIES];
    int n_entries = 0;

    if (multi_mode) {
        for (int i = 0; i < n_args; i++) {
            const char *arg = argv[optind + i];
            char *end;
            uint32_t addr = (uint32_t)strtoul(arg, &end, 0);
            if (*end != ':') {
                fprintf(stderr, "Error: expected addr:file, got '%s'\n", arg);
                goto cleanup;
            }
            const char *path = end + 1;
            size_t sz = 0;
            uint8_t *data = read_file(path, &sz);
            if (!data) goto cleanup;
            if (sz > UINT32_MAX) { fprintf(stderr, "%s: too large\n", path); free(data); goto cleanup; }
            entries[n_entries++] = (entry_t){ addr, data, (uint32_t)sz, path };
        }
    } else {
        const char *path = argv[optind];
        size_t sz = 0;
        uint8_t *data = read_file(path, &sz);
        if (!data) return 1;
        if (sz > UINT32_MAX) { fprintf(stderr, "%s: too large\n", path); free(data); return 1; }
        entries[n_entries++] = (entry_t){ 0, data, (uint32_t)sz, path };
    }

    printf("Port  : %s  %" PRIu32 " baud  %s\n",
           port, baud, gpio_mode == LINUX_GPIO_DTR_RTS ? "dtr-rts" : "none");

    /* ── initialise port ── */
    linux_port_t lport = {
        .port.ops  = &linux_uart_ops,
        .device    = port,
        .baudrate  = baud,
        .gpio_mode = gpio_mode,
    };

    esp_loader_t loader;
    if (esp_loader_init_uart(&loader, &lport.port) != ESP_LOADER_SUCCESS) {
        goto cleanup;
    }

    /* ── connect once ── */
    if (do_connect(&loader, use_stub, baud, HIGHER_BAUD) != 0) {
        esp_loader_deinit(&loader);
        goto cleanup;
    }

    /* ── flash all entries ── */
    int rc = 0;

    if (multi_mode) {
        for (int i = 0; i < n_entries && rc == 0; i++) {
            printf("\n[%d/%d] %s → 0x%08" PRIx32 " (%" PRIu32 " B)\n",
                   i + 1, n_entries, entries[i].path,
                   entries[i].addr, entries[i].size);
            rc = flash_region(&loader, entries[i].data,
                              entries[i].size, entries[i].addr);
        }
    } else {
        uint8_t *data = entries[0].data;
        uint32_t size = entries[0].size;
        bool is_elf = (size >= 4 &&
                       data[0] == 0x7F && data[1] == 'E' &&
                       data[2] == 'L'  && data[3] == 'F');

        if (!addr_set) address = is_elf ? 0x10000U : 0x0U;

        printf("File  : %s (%s, %" PRIu32 " B)\n",
               entries[0].path, is_elf ? "ELF" : "BIN", size);

        rc = is_elf
             ? flash_elf(&loader, data, size, address)
             : flash_region(&loader, data, size, address);
    }

    if (rc == 0) {
        printf("\nAll done. Resetting target...\n");
        esp_loader_reset_target(&loader);
    }

    esp_loader_deinit(&loader);

cleanup:
    for (int i = 0; i < n_entries; i++) free(entries[i].data);
    return rc ? 1 : 0;
}
