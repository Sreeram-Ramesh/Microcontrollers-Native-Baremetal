// flash_store.c — W25Q64-compatible SPI NOR flash driver + structured storage
#include "flash_store.h"
#include "hardware/spi.h"
#include "hardware/gpio.h"
#include <string.h>

// ── SPI helpers ───────────────────────────────────────────────────────────────
static inline void cs_lo(void) { gpio_put(FLASH_CS_PIN, 0); }
static inline void cs_hi(void) { gpio_put(FLASH_CS_PIN, 1); }

static void spi_tx(const uint8_t *buf, size_t n) {
    spi_write_blocking(FLASH_SPI, buf, n);
}
static void spi_rx(uint8_t *buf, size_t n) {
    spi_read_blocking(FLASH_SPI, 0x00, buf, n);
}

// Send one command byte (address 0–3 bytes) with no read-back
static void cmd3(uint8_t cmd, uint32_t addr) {
    uint8_t b[4] = { cmd,
                     (addr >> 16) & 0xFF,
                     (addr >>  8) & 0xFF,
                      addr        & 0xFF };
    spi_tx(b, 4);
}

// ── W25Q64 commands ───────────────────────────────────────────────────────────
#define CMD_READ_ID     0x9F
#define CMD_READ        0x03
#define CMD_WREN        0x06
#define CMD_PAGE_PROG   0x02
#define CMD_SECT_ERASE  0x20
#define CMD_READ_SR1    0x05

static void wait_busy(void) {
    uint8_t cmd = CMD_READ_SR1, sr;
    do {
        cs_lo();
        spi_tx(&cmd, 1);
        spi_rx(&sr, 1);
        cs_hi();
    } while (sr & 0x01);  // BUSY bit
}

static void write_enable(void) {
    uint8_t cmd = CMD_WREN;
    cs_lo(); spi_tx(&cmd, 1); cs_hi();
}

// ── CRC-32 (IEEE 802.3, no LUT — small enough for firmware) ──────────────────
static uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t n) {
    crc = ~crc;
    for (size_t i = 0; i < n; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++)
            crc = (crc >> 1) ^ (0xEDB88320u & -(crc & 1));
    }
    return ~crc;
}

// ── Public: init ─────────────────────────────────────────────────────────────
bool flash_init(void) {
    spi_init(FLASH_SPI, 8000000);  // 8 MHz — safe for most NOR flash
    gpio_set_function(FLASH_SCK_PIN,  GPIO_FUNC_SPI);
    gpio_set_function(FLASH_MOSI_PIN, GPIO_FUNC_SPI);
    gpio_set_function(FLASH_MISO_PIN, GPIO_FUNC_SPI);
    gpio_init(FLASH_CS_PIN);
    gpio_set_dir(FLASH_CS_PIN, GPIO_OUT);
    cs_hi();
    sleep_ms(5);

    // Read JEDEC ID — manufacturer should be 0xEF (Winbond) or similar
    uint8_t cmd = CMD_READ_ID, id[3] = {0};
    cs_lo(); spi_tx(&cmd, 1); spi_rx(id, 3); cs_hi();
    // Accept any non-zero, non-FF manufacturer ID
    return (id[0] != 0x00 && id[0] != 0xFF);
}

// ── Raw sector erase (4 KB) ───────────────────────────────────────────────────
static void sector_erase(uint32_t addr) {
    write_enable();
    cs_lo(); cmd3(CMD_SECT_ERASE, addr); cs_hi();
    wait_busy();
}

// ── Raw page program (up to 256 bytes, must be page-aligned) ─────────────────
static void page_program(uint32_t addr, const uint8_t *data, size_t len) {
    write_enable();
    cs_lo();
    cmd3(CMD_PAGE_PROG, addr);
    spi_tx(data, len);
    cs_hi();
    wait_busy();
}

// ── Raw read ─────────────────────────────────────────────────────────────────
static void flash_read_raw(uint32_t addr, uint8_t *buf, size_t len) {
    cs_lo();
    cmd3(CMD_READ, addr);
    spi_rx(buf, len);
    cs_hi();
}

// ── Public: save data ─────────────────────────────────────────────────────────
// Save-data lives at sector 0 (address 0x000000), one 256-byte page.

bool flash_save_load(SaveData *out) {
    flash_read_raw(0x000000, (uint8_t *)out, sizeof(SaveData));
    if (out->magic != SAVE_MAGIC) return false;
    uint32_t calc = crc32_update(0, (uint8_t *)out, sizeof(SaveData) - 4);
    return calc == out->crc32;
}

void flash_save_store(const SaveData *in) {
    // Build a mutable copy so we can stamp the CRC
    SaveData tmp;
    memcpy(&tmp, in, sizeof(SaveData));
    tmp.magic = SAVE_MAGIC;
    tmp.crc32 = crc32_update(0, (uint8_t *)&tmp, sizeof(SaveData) - 4);

    sector_erase(0x000000);
    page_program(0x000000, (uint8_t *)&tmp, sizeof(SaveData));
}

// ── Public: mood diary ────────────────────────────────────────────────────────
// Diary sector at 0x001000. Ring buffer of DIARY_CAPACITY (512) × 8-byte entries.

#define DIARY_BASE  0x001000u
#define ENTRY_SIZE  sizeof(DiaryEntry)   // 8

void flash_diary_append(const DiaryEntry *e, uint32_t *idx) {
    uint32_t slot    = (*idx) % DIARY_CAPACITY;
    uint32_t page_no = (slot * ENTRY_SIZE) / FLASH_PAGE_SIZE;
    uint32_t page_of = (slot * ENTRY_SIZE) % FLASH_PAGE_SIZE;
    uint32_t addr    = DIARY_BASE + page_no * FLASH_PAGE_SIZE;

    // If this entry starts a new sector (slot 0), erase first
    if (slot == 0) sector_erase(DIARY_BASE);

    // We can't program a partial page without a read-modify-write — instead
    // we pack FLASH_PAGE_SIZE/ENTRY_SIZE = 32 entries per page.
    // Only erase when we roll over to a new page at a sector boundary.
    // For simplicity: read the page, patch the entry, write it back.
    uint8_t page_buf[FLASH_PAGE_SIZE];
    flash_read_raw(addr, page_buf, FLASH_PAGE_SIZE);
    memcpy(page_buf + page_of, e, ENTRY_SIZE);

    // Erase is needed only when we move onto a fresh page
    // (first entry of each page) because NOR flash can only clear bits.
    if (page_of == 0) {
        // Check if page is blank (all 0xFF): if yes just program, else erase sector first.
        bool blank = true;
        for (int i = 0; i < (int)FLASH_PAGE_SIZE; i++) {
            if (page_buf[i] != 0xFF) { blank = false; break; }
        }
        if (!blank) {
            // This page belongs to the only sector — re-erase and rewrite all
            // pages before this one from a cached read.
            // Simple approach: erase whole sector, rewrite pages 0..page_no
            // (we don't cache old pages here, so just erase+write current page)
            sector_erase(DIARY_BASE);
        }
    }

    page_program(addr, page_buf, FLASH_PAGE_SIZE);
    (*idx)++;
}

// ── Custom sprite (32 bytes at sector 0x002000) ───────────────────────────────
#define SPRITE_BASE  0x002000u

bool flash_custom_sprite_load(uint8_t sprite[32]) {
    flash_read_raw(SPRITE_BASE, sprite, 32);
    return sprite[0] != 0xFF;   // blank flash = no custom sprite saved yet
}

void flash_custom_sprite_save(const uint8_t sprite[32]) {
    sector_erase(SPRITE_BASE);
    page_program(SPRITE_BASE, sprite, 32);
}

int flash_diary_read_last(DiaryEntry *out, int n, uint32_t idx) {
    if (idx == 0) return 0;
    int count = (idx < (uint32_t)n) ? (int)idx : n;
    for (int i = 0; i < count; i++) {
        int slot = (int)((idx - count + i) % DIARY_CAPACITY);
        uint32_t addr = DIARY_BASE + slot * ENTRY_SIZE;
        flash_read_raw(addr, (uint8_t *)&out[i], ENTRY_SIZE);
    }
    return count;
}
