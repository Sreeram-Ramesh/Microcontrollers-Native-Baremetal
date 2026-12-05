// flash_store.h — SPI NOR flash (W25Q64 / 64Mbit) driver + structured storage
// SPI0: MOSI=GP3, MISO=GP4, SCLK=GP6, CS=GP7 (active-low, manual GPIO)
//
// Flash layout (8 MB total):
//   0x000000 – 0x000FFF  (4 KB)  : SaveData   (one page used)
//   0x001000 – 0x001FFF  (4 KB)  : Mood diary ring buffer (512 × 8 B entries)
//   0x002000 – 0x7FFFFF  (~8 MB) : Reserved / future OTA slot

#pragma once
#include "pico/stdlib.h"
#include <stdint.h>
#include <stdbool.h>

// ── SPI wiring ────────────────────────────────────────────────────────────────
#define FLASH_SPI       spi0
#define FLASH_MOSI_PIN  3
#define FLASH_MISO_PIN  4
#define FLASH_SCK_PIN   6
#define FLASH_CS_PIN    7

// ── Geometry ─────────────────────────────────────────────────────────────────
#define FLASH_SECTOR_SIZE   4096u
#define FLASH_PAGE_SIZE      256u
#define DIARY_CAPACITY       512u   // entries in ring buffer

// ── Save-data layout (fits in one 256-byte page) ──────────────────────────────
#define SAVE_MAGIC  0x464C5454UL    // "FLTT"

typedef struct __attribute__((packed)) {
    uint32_t magic;
    // Pet stats (last known before power-off)
    int8_t   hunger;
    int8_t   hydration;
    int8_t   happiness;
    int8_t   clean;
    // High scores
    uint16_t hi_feed;
    uint16_t hi_flap;
    // Session counter
    uint32_t sessions;
    // Diary write cursor
    uint32_t diary_idx;
    // Bird name (null-terminated, up to 11 chars + NUL)
    char     bird_name[12];
    // Lifetime frame counter (accumulated across all sessions for life-stage)
    uint32_t lifetime_frames;
    // Current life stage (0=Egg … 4=Elder), cached for fast boot
    uint8_t  life_stage;
    // Padding to fill page, then CRC
    uint8_t  _pad[207];
    uint32_t crc32;                 // CRC32 of bytes [0..251]
} SaveData;                         // 252 bytes (fits in one 256-byte page)

// ── Mood-diary entry (8 bytes each, 512 entries = one 4 KB sector) ────────────
typedef struct __attribute__((packed)) {
    uint8_t  hunger;
    uint8_t  hydration;
    uint8_t  happiness;
    uint8_t  clean;
    uint32_t tick;          // g_frame value at log time (for ordering)
} DiaryEntry;               // 8 bytes

// ── Public API ────────────────────────────────────────────────────────────────

// Initialise SPI0 and verify flash presence (reads JEDEC ID).
// Returns true on success. Call once at startup before anything else.
bool flash_init(void);

// Load save data into *out. Returns true if magic + CRC are valid.
// On false the caller should start with fresh defaults.
bool flash_save_load(SaveData *out);

// Write *in to flash (erases sector 0 then programs one page).
void flash_save_store(const SaveData *in);

// Append one diary entry. Updates *idx (the caller keeps the cursor in SaveData).
void flash_diary_append(const DiaryEntry *e, uint32_t *idx);

// Read the last `n` diary entries (newest last) into out[0..n-1].
// Returns actual count copied (may be < n if diary is sparse).
int  flash_diary_read_last(DiaryEntry *out, int n, uint32_t idx);

// Custom sprite — 32 bytes stored at sector 0x002000.
// load returns true if a valid sprite was found (first byte != 0xFF).
bool flash_custom_sprite_load(uint8_t sprite[32]);
void flash_custom_sprite_save(const uint8_t sprite[32]);
