// Flutter Pet — v0.3
// RP2040 Zero · SH1106/SSD1306 128×64 · Buttons GP29(A) GP28(B) GP27(C)
// Buttons: active-HIGH (gpio_pull_down)
// I2C1: SDA=GP14, SCL=GP15  |  SPI0 Flash: MOSI=GP3 MISO=GP4 SCK=GP6 CS=GP7
//
// v0.3 additions:
//   - Persistent pet stats + high scores via SPI NOR flash (W25Q64)
//   - Mood diary: logs stats every ~5 min, viewable as sparkline (hold B 2 s)
//   - High-score display on game-over screen for both mini-games
//   - USB OTA: hold A+B+C for 5 s → USB mass-storage bootloader (drag-drop UF2)
//   - New bird sprites (proper head / eye / beak / tail silhouette)
//   - Easier Flappy collision (4 px grace on both axes)

#include "pico/stdlib.h"
#include "pico/bootrom.h"
#include "hardware/i2c.h"
#include "hardware/gpio.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "flash_store.h"

// ── Hardware ──────────────────────────────────────────────────────────────────
#define I2C_PORT  i2c1
#define PIN_SDA   14
#define PIN_SCL   15
#define OLED_ADDR 0x3C
#define OLED_W    128
#define OLED_H    64
#define PAGES     8

#define BTN_A  29
#define BTN_B  28
#define BTN_C  27

// ── Timing ────────────────────────────────────────────────────────────────────
#define FRAME_MS           40
#define STAT_DECAY_FRAMES  500      // ~20 s
#define DIARY_LOG_EVERY    15       // log every 15 decays (~5 min)
#define WATER_ALERT_FRAMES 30000
#define EXER_ALERT_FRAMES  67500
#define ALERT_FRAMES       75
#define OTA_HOLD_FRAMES    125      // 5 s to trigger USB OTA

// ── States ────────────────────────────────────────────────────────────────────
typedef enum { ST_MAIN, ST_FEED, ST_FLAPPY, ST_CLEAN, ST_ALERT, ST_DIARY, ST_NAME, ST_PIXEL } State;
typedef enum { AL_WATER, AL_EXERCISE, AL_HUNGER } AlertKind;

// ── Framebuffer ───────────────────────────────────────────────────────────────
static uint8_t fb[OLED_W * PAGES];

static inline void px(int x, int y, bool on) {
    if ((unsigned)x >= OLED_W || (unsigned)y >= OLED_H) return;
    uint8_t *b = &fb[y/8 * OLED_W + x];
    if (on) *b |=  (1 << (y & 7));
    else    *b &= ~(1 << (y & 7));
}
static void hline(int x1,int x2,int y){ for(int x=x1;x<=x2;x++) px(x,y,true); }
static void vline(int x,int y1,int y2){ for(int y=y1;y<=y2;y++) px(x,y,true); }
static void rect_fill(int x1,int y1,int x2,int y2){
    for(int y=y1;y<=y2;y++) hline(x1,x2,y);
}
static void rect_outline(int x1,int y1,int x2,int y2){
    hline(x1,x2,y1); hline(x1,x2,y2);
    vline(x1,y1,y2); vline(x2,y1,y2);
}
static void blit(const uint8_t *spr,int w,int h,int ox,int oy){
    int s=(w+7)/8;
    for(int y=0;y<h;y++) for(int x=0;x<w;x++){
        int bi=y*s+x/8,bit=7-(x%8);
        if((spr[bi]>>bit)&1) px(ox+x,oy+y,true);
    }
}

// ── OLED ─────────────────────────────────────────────────────────────────────
static void oled_cmd(uint8_t c){
    uint8_t b[2]={0x00,c};
    i2c_write_blocking(I2C_PORT,OLED_ADDR,b,2,false);
}
static void oled_init(void){
    i2c_init(I2C_PORT,400000);
    gpio_set_function(PIN_SDA,GPIO_FUNC_I2C);
    gpio_set_function(PIN_SCL,GPIO_FUNC_I2C);
    gpio_pull_up(PIN_SDA); gpio_pull_up(PIN_SCL);
    sleep_ms(10);
    uint8_t s[]={0xAE,0xD5,0x80,0xA8,63,0xD3,0x00,0x40,
                 0x8D,0x14,0xA1,0xC8,0xDA,0x12,0x81,0xCF,
                 0xA4,0xA6,0xAF};
    for(int i=0;i<(int)sizeof(s);i++) oled_cmd(s[i]);
}
static void oled_flush(void){
    uint8_t buf[OLED_W+1]; buf[0]=0x40;
    for(int p=0;p<PAGES;p++){
        oled_cmd(0xB0+p); oled_cmd(0x02); oled_cmd(0x10);
        memcpy(buf+1,&fb[p*OLED_W],OLED_W);
        i2c_write_blocking(I2C_PORT,OLED_ADDR,buf,OLED_W+1,false);
    }
}

// ── Font 5×8 (column-major LSB=top) ──────────────────────────────────────────
static const uint8_t FONT[][5]={
    [' ']={0x00,0x00,0x00,0x00,0x00},['!']={0x00,0x00,0x5F,0x00,0x00},
    [':']={0x00,0x36,0x36,0x00,0x00},['-']={0x08,0x08,0x08,0x08,0x08},
    ['/']={0x20,0x10,0x08,0x04,0x02},['<']={0x08,0x14,0x22,0x41,0x00},
    ['>']={0x00,0x41,0x22,0x14,0x08},['_']={0x40,0x40,0x40,0x40,0x40},
    ['0']={0x3E,0x51,0x49,0x45,0x3E},['1']={0x00,0x42,0x7F,0x40,0x00},
    ['2']={0x42,0x61,0x51,0x49,0x46},['3']={0x21,0x41,0x45,0x4B,0x31},
    ['4']={0x18,0x14,0x12,0x7F,0x10},['5']={0x27,0x45,0x45,0x45,0x39},
    ['6']={0x3C,0x4A,0x49,0x49,0x30},['7']={0x01,0x71,0x09,0x05,0x03},
    ['8']={0x36,0x49,0x49,0x49,0x36},['9']={0x06,0x49,0x49,0x29,0x1E},
    ['A']={0x7C,0x12,0x11,0x12,0x7C},['B']={0x7F,0x49,0x49,0x49,0x36},
    ['C']={0x3E,0x41,0x41,0x41,0x22},['D']={0x7F,0x41,0x41,0x22,0x1C},
    ['E']={0x7F,0x49,0x49,0x49,0x41},['F']={0x7F,0x09,0x09,0x09,0x01},
    ['G']={0x3E,0x41,0x49,0x49,0x7A},['H']={0x7F,0x08,0x08,0x08,0x7F},
    ['I']={0x00,0x41,0x7F,0x41,0x00},['J']={0x20,0x40,0x41,0x3F,0x01},
    ['K']={0x7F,0x08,0x14,0x22,0x41},['L']={0x7F,0x40,0x40,0x40,0x40},
    ['M']={0x7F,0x02,0x04,0x02,0x7F},['N']={0x7F,0x04,0x08,0x10,0x7F},
    ['O']={0x3E,0x41,0x41,0x41,0x3E},['P']={0x7F,0x09,0x09,0x09,0x06},
    ['Q']={0x3E,0x41,0x51,0x21,0x5E},['R']={0x7F,0x09,0x19,0x29,0x46},
    ['S']={0x26,0x49,0x49,0x49,0x32},['T']={0x01,0x01,0x7F,0x01,0x01},
    ['U']={0x3F,0x40,0x40,0x40,0x3F},['V']={0x1F,0x20,0x40,0x20,0x1F},
    ['W']={0x3F,0x40,0x38,0x40,0x3F},['X']={0x63,0x14,0x08,0x14,0x63},
    ['Y']={0x07,0x08,0x70,0x08,0x07},['Z']={0x61,0x51,0x49,0x45,0x43},
};
static void text(const char *s,int x,int y){
    for(;*s;s++,x+=6){
        uint8_t c=(uint8_t)*s; if(c>='a'&&c<='z')c-=32;
        const uint8_t *col=FONT[c];
        for(int i=0;i<5;i++){uint8_t b=col[i];
            for(int r=0;r<8;r++) if((b>>r)&1) px(x+i,y+r,true);}
    }
}
static void text_c(const char *s,int y){
    text(s,(OLED_W-(int)strlen(s)*6)/2,y);
}
static void textf(int x,int y,const char *fmt,...){
    char buf[32]; va_list ap; va_start(ap,fmt); vsnprintf(buf,sizeof(buf),fmt,ap); va_end(ap);
    text(buf,x,y);
}

// ── Life stage ────────────────────────────────────────────────────────────────
#define LIFE_STAGES       5
// At 40 ms/frame = 25 fps; 1 week = 604800 s × 25 = 15 120 000 frames
#define FRAMES_PER_WEEK   15120000UL
static const char *STAGE_NAME[LIFE_STAGES] = {"EGG","CHICK","FLEDGLING","ADULT","ELDER"};

// ── Sprites (v0.2 improved bird + original icons) ────────────────────────────
// All 16×16, row-major MSB-first

// ── Stage 0: EGG ─────────────────────────────────────────────────────────────
static const uint8_t SPR_EGG[] = {
    0x00,0x00, 0x00,0x00, 0x03,0xC0, 0x07,0xE0,
    0x0F,0xF0, 0x1F,0xF8, 0x1F,0xF8, 0x3F,0xFC,
    0x3F,0xFC, 0x1F,0xF8, 0x1F,0xF8, 0x0F,0xF0,
    0x07,0xE0, 0x03,0xC0, 0x00,0x00, 0x00,0x00
};
static const uint8_t SPR_EGG_CRACK[] = {   // "flap" = wobble with crack
    0x00,0x00, 0x00,0x00, 0x03,0xC0, 0x07,0xE0,
    0x0F,0x70, 0x1E,0xF8, 0x1D,0xF8, 0x3B,0xFC,
    0x3F,0xFC, 0x1F,0xF8, 0x1F,0xF8, 0x0F,0xF0,
    0x07,0xE0, 0x03,0xC0, 0x00,0x00, 0x00,0x00
};
static const uint8_t SPR_EGG_SAD[] = {     // cracked top
    0x00,0x00, 0x00,0x00, 0x03,0xC0, 0x05,0xA0,
    0x0A,0x50, 0x1F,0xF8, 0x1F,0xF8, 0x3F,0xFC,
    0x3F,0xFC, 0x1F,0xF8, 0x1F,0xF8, 0x0F,0xF0,
    0x07,0xE0, 0x03,0xC0, 0x00,0x00, 0x00,0x00
};
static const uint8_t SPR_EGG_HAPPY[] = {   // egg with tiny sparkles
    0x00,0x00, 0x40,0x02, 0x03,0xC0, 0x07,0xE0,
    0x0F,0xF0, 0x1F,0xF8, 0x1F,0xF8, 0x3F,0xFC,
    0x3F,0xFC, 0x1F,0xF8, 0x1F,0xF8, 0x0F,0xF0,
    0x07,0xE0, 0x03,0xC0, 0x40,0x02, 0x00,0x00
};

// ── Stage 1: CHICK ────────────────────────────────────────────────────────────
static const uint8_t SPR_CHICK[] = {
    0x00,0x00, 0x00,0x00, 0x07,0x80, 0x0F,0xC0,
    0x0B,0xC0, 0x0F,0xE0, 0x1F,0xC0, 0x3F,0xC0,
    0x3F,0x80, 0x1F,0x80, 0x1F,0x00, 0x0E,0x00,
    0x00,0x00, 0x00,0x00, 0x00,0x00, 0x00,0x00
};
static const uint8_t SPR_CHICK_FLAP[] = {
    0x00,0x00, 0x00,0x00, 0x07,0x80, 0x0F,0xC0,
    0x0B,0xC0, 0x0F,0xE0, 0x3F,0xC0, 0x7F,0xC0,
    0x3F,0x80, 0x1F,0x80, 0x1F,0x00, 0x0E,0x00,
    0x00,0x00, 0x00,0x00, 0x00,0x00, 0x00,0x00
};
static const uint8_t SPR_CHICK_SAD[] = {
    0x00,0x00, 0x00,0x00, 0x07,0x80, 0x0F,0xC0,
    0x0F,0xC0, 0x09,0xA0, 0x1F,0x80, 0x1F,0x80,
    0x1F,0x80, 0x0F,0x00, 0x0E,0x00, 0x04,0x00,
    0x00,0x00, 0x00,0x00, 0x00,0x00, 0x00,0x00
};
static const uint8_t SPR_CHICK_HAPPY[] = {
    0x00,0x00, 0x00,0x00, 0x07,0x80, 0x0F,0xC0,
    0x09,0xC0, 0x0F,0xE0, 0x1F,0xE0, 0x3F,0xE0,
    0x3F,0x80, 0x1F,0x80, 0x1F,0x00, 0x0E,0x00,
    0x00,0x00, 0x00,0x00, 0x00,0x00, 0x00,0x00
};

// ── Stage 3: ADULT ────────────────────────────────────────────────────────────
// Like fledgling but with a small crest (3-pixel spike at top-right of head)
static const uint8_t SPR_ADULT[] = {
    0x00,0x40, 0x03,0xC0, 0x0F,0xE0, 0x1F,0xF0,
    0x1B,0xF0, 0x13,0xF0, 0x1F,0xFC, 0x3F,0xF8,
    0x7F,0xF8, 0x6F,0xF0, 0x67,0xF0, 0x7F,0xE0,
    0x3F,0xC0, 0x3F,0x00, 0x60,0x00, 0x00,0x00
};
static const uint8_t SPR_ADULT_FLAP[] = {
    0x00,0x40, 0x03,0xC0, 0x0F,0xE0, 0x1F,0xF0,
    0x1B,0xF0, 0x13,0xF0, 0x1F,0xFC, 0x7F,0xF8,
    0xFF,0xF8, 0x3F,0xF0, 0x27,0xF0, 0x3F,0xE0,
    0x1F,0xC0, 0x1F,0x00, 0x60,0x00, 0x00,0x00
};

// ── Stage 4: ELDER ────────────────────────────────────────────────────────────
// Fat and round with a little crown
static const uint8_t SPR_ELDER[] = {
    0x01,0x40, 0x03,0xC0, 0x0F,0xE0, 0x1F,0xF0,
    0x1B,0xF0, 0x13,0xF0, 0x1F,0xFC, 0x7F,0xFC,
    0xFF,0xFC, 0xEF,0xF8, 0xE7,0xF8, 0xFF,0xF0,
    0x7F,0xE0, 0x7F,0x00, 0x70,0x00, 0x00,0x00
};
static const uint8_t SPR_ELDER_FLAP[] = {
    0x01,0x40, 0x03,0xC0, 0x0F,0xE0, 0x1F,0xF0,
    0x1B,0xF0, 0x13,0xF0, 0x1F,0xFC, 0xFF,0xFC,
    0xFF,0xFC, 0x7F,0xF8, 0x67,0xF8, 0xFF,0xF0,
    0x7F,0xE0, 0x7F,0x00, 0x70,0x00, 0x00,0x00
};

static const uint8_t SPR_IDLE[] = {
    0x00,0x00, 0x07,0xC0, 0x0F,0xE0, 0x1F,0xF0,
    0x1B,0xF0, 0x13,0xF0, 0x1F,0xFC, 0x3F,0xF0,
    0x7F,0xF0, 0x67,0xF0, 0x67,0xF0, 0x7F,0xE0,
    0x3F,0xC0, 0x3F,0x00, 0x60,0x00, 0x00,0x00
};
static const uint8_t SPR_FLAP[] = {
    0x00,0x00, 0x07,0xC0, 0x0F,0xE0, 0x1F,0xF0,
    0x1B,0xF0, 0x13,0xF0, 0x1F,0xFC, 0x7F,0xF0,
    0xFF,0xF0, 0x3F,0xF0, 0x27,0xF0, 0x3F,0xE0,
    0x1F,0xC0, 0x1F,0x00, 0x60,0x00, 0x00,0x00
};
static const uint8_t SPR_SAD[] = {
    0x00,0x00, 0x07,0xC0, 0x0F,0xE0, 0x1F,0xF0,
    0x1F,0xF0, 0x15,0x70, 0x1F,0xE0, 0x1F,0xE0,
    0x3F,0xE0, 0x33,0xE0, 0x33,0xE0, 0x3F,0x80,
    0x1F,0x80, 0x1E,0x00, 0x30,0x00, 0x00,0x00
};
static const uint8_t SPR_HAPPY[] = {
    0x00,0x00, 0x07,0xC0, 0x0F,0xE0, 0x1F,0xF0,
    0x19,0xF0, 0x11,0xF0, 0x1F,0xFE, 0x3F,0xFC,
    0x7F,0xF8, 0x67,0xF0, 0x67,0xF0, 0x7F,0xE0,
    0x3F,0xC0, 0x3F,0x00, 0x60,0x00, 0x00,0x00
};
// Stage sprite lookup — must be AFTER all sprite arrays
typedef struct { const uint8_t *idle,*flap,*sad,*happy; } StageSpr;
static const StageSpr STAGE_SPR[LIFE_STAGES] = {
    { SPR_EGG,    SPR_EGG_CRACK,  SPR_EGG_SAD,   SPR_EGG_HAPPY   },
    { SPR_CHICK,  SPR_CHICK_FLAP, SPR_CHICK_SAD,  SPR_CHICK_HAPPY },
    { SPR_IDLE,   SPR_FLAP,       SPR_SAD,        SPR_HAPPY       },
    { SPR_ADULT,  SPR_ADULT_FLAP, SPR_SAD,        SPR_HAPPY       },
    { SPR_ELDER,  SPR_ELDER_FLAP, SPR_SAD,        SPR_HAPPY       },
};
// 8×8 icons
static const uint8_t SPR_BUG[]   ={0x24,0x66,0xBD,0xFF,0xFF,0xBD,0x42,0x00};
static const uint8_t SPR_SEED[]  ={0x00,0x18,0x3C,0x7E,0x7E,0x3C,0x18,0x00};
static const uint8_t SPR_WORM[]  ={0x14,0x2A,0x55,0xAA,0x55,0x2A,0x14,0x00};
static const uint8_t SPR_DROP[]  ={0x04,0x0E,0x1F,0x3F,0x3F,0x3F,0x1E,0x00};
static const uint8_t SPR_STAR[]  ={0x08,0x49,0x2A,0x1C,0x1C,0x2A,0x49,0x08};
static const uint8_t SPR_HEART[] ={0x00,0x36,0x7F,0x7F,0x3E,0x1C,0x08,0x00};
static const uint8_t SPR_BOLT[]  ={0x06,0x0C,0x18,0x7E,0x7E,0x0C,0x18,0x00};
static const uint8_t SPR_BUBBLE[]={0x3C,0x42,0x81,0x99,0x81,0x42,0x3C,0x00};
static const uint8_t SPR_NOTE[]  ={0x1C,0x1E,0x1A,0x18,0x78,0xF8,0x70,0x00};
static const uint8_t SPR_USB[]   ={0x1C,0x08,0x49,0x7F,0x49,0x08,0x1C,0x00};

// ── Buttons ───────────────────────────────────────────────────────────────────
typedef struct { bool prev; bool edge; bool held; uint32_t held_frames; } Btn;
static Btn bA, bB, bC;
static void btn_update(Btn *b, uint pin) {
    bool now = gpio_get(pin);
    b->edge = (now && !b->prev);
    b->prev = now;
    if (now) b->held_frames++; else b->held_frames = 0;
    b->held = now;
}

// ── Pet state ─────────────────────────────────────────────────────────────────
static int8_t pet_hunger    = 4;
static int8_t pet_hydration = 4;
static int8_t pet_happiness = 4;
static int8_t pet_clean     = 4;
static uint16_t hi_feed     = 0;
static uint16_t hi_flap     = 0;
static char     bird_name[12]    = "FLUTTER";
static uint32_t g_frame          = 0;   // forward-declared; also set in main loop
static uint8_t  g_life_stage     = 2;        // start as fledgling until we know
static uint32_t g_lifetime_base  = 0;        // lifetime frames at boot
static uint8_t  g_custom_spr[32];
static bool     g_has_custom     = false;
static inline int8_t clamp5(int v){ return v<0?0:v>5?5:v; }

static uint8_t compute_stage(uint32_t frames) {
    uint32_t weeks = frames / FRAMES_PER_WEEK;
    return weeks >= LIFE_STAGES-1 ? LIFE_STAGES-1 : (uint8_t)weeks;
}

static const uint8_t *stage_sprite_idle(void) {
    if (g_has_custom && g_life_stage >= 2) return g_custom_spr;
    return STAGE_SPR[g_life_stage].idle;
}
static const uint8_t *stage_sprite_flap(void) {
    if (g_has_custom && g_life_stage >= 2) return g_custom_spr;
    return STAGE_SPR[g_life_stage].flap;
}

// ── Flash save helpers ────────────────────────────────────────────────────────
static SaveData g_save;
static bool     g_flash_ok = false;

static void save_to_flash(void) {
    if (!g_flash_ok) return;
    g_save.hunger     = pet_hunger;
    g_save.hydration  = pet_hydration;
    g_save.happiness  = pet_happiness;
    g_save.clean      = pet_clean;
    g_save.hi_feed         = hi_feed;
    g_save.hi_flap         = hi_flap;
    g_save.lifetime_frames = g_lifetime_base + g_frame;
    g_save.life_stage      = compute_stage(g_save.lifetime_frames);
    g_life_stage           = g_save.life_stage;
    strncpy(g_save.bird_name, bird_name, sizeof(g_save.bird_name)-1);
    g_save.bird_name[sizeof(g_save.bird_name)-1] = '\0';
    flash_save_store(&g_save);
}

// ── Global frame counter & state ─────────────────────────────────────────────
// g_frame declared earlier (needed by save_to_flash)
static State    g_state    = ST_MAIN;
static int      g_menu     = 0;
static uint32_t g_decay_t  = 0;
static uint32_t g_water_t  = 0;
static uint32_t g_exer_t   = 0;
static uint32_t g_diary_decays = 0;  // count decays since last diary log
static AlertKind g_alert;
static uint32_t  g_alert_end = 0;
static int      g_scroll   = 0;

// ── Ground ────────────────────────────────────────────────────────────────────
static void draw_ground(int y) {
    hline(0, OLED_W-1, y);
    for (int x=0; x<OLED_W; x+=6)
        { int d=((x+g_scroll)%OLED_W); px(d,y+1,true); px((d+1)%OLED_W,y+1,true); }
}

// ── Stat bar ──────────────────────────────────────────────────────────────────
static void stat_bar(const uint8_t *icon, int8_t val, int x, int y) {
    blit(icon, 8,8, x, y);
    x += 10;
    for (int i=0; i<5; i++) {
        int bx = x + i*5;
        rect_outline(bx,y+1,bx+3,y+6);
        if (i < val) rect_fill(bx+1,y+2,bx+2,y+5);
    }
}

// ── MAIN ──────────────────────────────────────────────────────────────────────
static void draw_main(void) {
    const uint8_t *spr;
    if      (pet_happiness >= 4)  spr = ((g_frame/6)%2) ? stage_sprite_flap() : STAGE_SPR[g_life_stage].happy;
    else if (pet_hunger   <= 1)   spr = STAGE_SPR[g_life_stage].sad;
    else if (pet_happiness <= 1)  spr = STAGE_SPR[g_life_stage].sad;
    else                          spr = stage_sprite_idle();
    int bob = (g_frame/8)%2;
    blit(spr, 16,16, 56, 14+bob);
    if (pet_happiness >= 4 && (g_frame/12)%4 < 2) blit(SPR_NOTE,8,8,76,12);
    // Stage label top-right (3-4 chars)
    text(STAGE_NAME[g_life_stage], 128 - (int)strlen(STAGE_NAME[g_life_stage])*6, 1);

    draw_ground(33);

    stat_bar(SPR_DROP,  pet_hydration, 0,  38);
    stat_bar(SPR_HEART, pet_happiness, 64, 38);
    stat_bar(SPR_BUG,   pet_hunger,    0,  51);
    stat_bar(SPR_STAR,  pet_clean,     64, 51);
    vline(62, 36, 63);

    static const char *tabs[]={"FEED","PLAY","WASH"};
    for (int i=0;i<3;i++){
        int tx=4+i*43;
        if (i==g_menu){
            rect_fill(tx-2,0,tx+23,10);
            for (int ci=0;ci<4;ci++){
                uint8_t c=tabs[i][ci]; if(c>='A'&&c<='Z'){}
                const uint8_t *col=FONT[(uint8_t)c];
                for(int fi=0;fi<5;fi++){uint8_t b=col[fi];
                    for(int r=0;r<8;r++) if((b>>r)&1) px(tx+ci*6+fi,r+1,false);}
            }
        } else {
            text(tabs[i],tx,1);
        }
    }
}

// ── FEED ─────────────────────────────────────────────────────────────────────
#define FEED_ITEMS 4
static struct{int x,y;bool on;int kind;} food[FEED_ITEMS];
static int feed_px, feed_caught, feed_missed;
static const uint8_t *FOODS[]={SPR_BUG,SPR_SEED,SPR_WORM};

static void feed_init(void){
    for(int i=0;i<FEED_ITEMS;i++) food[i].on=false;
    feed_px=56; feed_caught=0; feed_missed=0;
}
static void feed_update(bool left,bool right){
    if(left  && feed_px>4)         feed_px-=4;
    if(right && feed_px<OLED_W-20) feed_px+=4;
    if((g_frame%25)==0){
        for(int i=0;i<FEED_ITEMS;i++) if(!food[i].on){
            food[i].x=4+rand()%(OLED_W-12);
            food[i].y=0; food[i].on=true; food[i].kind=rand()%3; break;
        }
    }
    for(int i=0;i<FEED_ITEMS;i++){
        if(!food[i].on) continue;
        food[i].y+=2;
        if(food[i].y>=44 && food[i].x>=feed_px-4 && food[i].x<=feed_px+16){
            food[i].on=false; feed_caught++;
            pet_hunger=clamp5(pet_hunger+1);
            if(feed_caught > hi_feed){ hi_feed=(uint16_t)feed_caught; save_to_flash(); }
        } else if(food[i].y>OLED_H){ food[i].on=false; feed_missed++; }
    }
}
static void draw_feed(void){
    text("FEED",51,0);
    for(int i=0;i<FEED_ITEMS;i++)
        if(food[i].on) blit(FOODS[food[i].kind],8,8,food[i].x,food[i].y);
    bool flap=false;
    for(int i=0;i<FEED_ITEMS;i++)
        if(food[i].on&&food[i].y>36&&food[i].x>=feed_px-4&&food[i].x<=feed_px+16){flap=true;break;}
    blit(flap?SPR_FLAP:SPR_IDLE,16,16,feed_px,46);
    draw_ground(62);
    textf(0,0,"GOT%d",feed_caught);
    textf(80,0,"HI%d",hi_feed);
    stat_bar(SPR_BUG,pet_hunger,80,55);
    text("A< C> B:BACK",1,55);
}

// ── FLAPPY ────────────────────────────────────────────────────────────────────
#define NPIPES 3
#define PW     7
#define PG     22   // wider gap → easier
#define PS     48
#define GND    53

static struct{int x,gy;} pipes[NPIPES];
static int fl_y,fl_vy,fl_score;
static bool fl_alive,fl_started;

static void flappy_init(void){
    fl_y=24; fl_vy=0; fl_score=0; fl_alive=true; fl_started=false;
    for(int i=0;i<NPIPES;i++){
        pipes[i].x=64+i*PS; pipes[i].gy=10+rand()%28;
    }
}
static void flappy_update(bool flap){
    if(!fl_alive) return;
    if(!fl_started){if(flap)fl_started=true; else return;}
    if(flap) fl_vy=-4;
    fl_vy=fl_vy<5?fl_vy+1:5;
    fl_y+=fl_vy;
    if(fl_y>=GND-10){fl_y=GND-10;fl_alive=false;}
    if(fl_y<0){fl_y=0;fl_vy=0;}
    for(int i=0;i<NPIPES;i++){
        pipes[i].x-=2;
        if(pipes[i].x<-PW){
            pipes[i].x=OLED_W+rand()%16; pipes[i].gy=10+rand()%28;
            fl_score++;
            pet_happiness=clamp5(pet_happiness+(fl_score%5==0?1:0));
            if(fl_score>(int)hi_flap){ hi_flap=(uint16_t)fl_score; save_to_flash(); }
        }
        // ── Shrunken hitbox: 4 px grace on each side ──────────────────────
        bool xhit=(pipes[i].x < 32) && (pipes[i].x+PW > 24);
        bool yhit=(fl_y+3 < pipes[i].gy) || (fl_y+7 > pipes[i].gy+PG);
        if(xhit&&yhit) fl_alive=false;
    }
}
static void draw_flappy(void){
    for(int i=0;i<NPIPES;i++){
        int px_=pipes[i].x, gy=pipes[i].gy;
        if(gy>0) rect_fill(px_,0,px_+PW-1,gy-1);
        rect_fill(px_,gy+PG,px_+PW-1,GND-1);
        hline(px_-1,px_+PW,gy-1); hline(px_-1,px_+PW,gy+PG);
    }
    blit((fl_vy<0)?SPR_FLAP:SPR_IDLE,16,16,20,fl_y);
    draw_ground(GND);
    textf(0,0,"HI%d",hi_flap);
    textf(OLED_W-18,0,"%d",fl_score);
    if(!fl_started) text_c("TAP A TO START",26);
    if(!fl_alive){
        rect_fill(16,16,111,47); rect_outline(16,16,111,47);
        text_c("GAME OVER",19);
        textf(24,27,"SCORE:%d  HI:%d",fl_score,hi_flap);
        text_c("A:RETRY  B:BACK",37);
    }
}

// ── CLEAN ─────────────────────────────────────────────────────────────────────
static int wash_anim=0, drink_anim=0;
static void clean_init(void){wash_anim=0;drink_anim=0;}
static void clean_update(bool wash,bool drink){
    if(wash) {wash_anim=10; pet_clean=clamp5(pet_clean+1);}
    if(drink){drink_anim=10; pet_hydration=clamp5(pet_hydration+1); g_water_t=g_frame;}
    if(wash_anim>0)  wash_anim--;
    if(drink_anim>0) drink_anim--;
}
static void draw_clean(void){
    text("WASH",0,0); text("DRINK",86,0);
    const uint8_t *spr=(wash_anim||drink_anim)?SPR_HAPPY:SPR_IDLE;
    blit(spr,16,16,56,20);
    if(wash_anim>0){int t=wash_anim; blit(SPR_BUBBLE,8,8,40-t,14); blit(SPR_BUBBLE,8,8,40-t,30); blit(SPR_BUBBLE,8,8,32,14-t/2);}
    if(drink_anim>0){int t=10-drink_anim; blit(SPR_DROP,8,8,74,14+t*2);}
    if(!wash_anim&&!drink_anim&&(g_frame/10)%2) blit(SPR_STAR,8,8,52,8);
    draw_ground(42);
    stat_bar(SPR_STAR,pet_clean,0,47);
    stat_bar(SPR_DROP,pet_hydration,64,47);
    text("A:WASH  B:DRINK  C:BACK",0,57);
}

// ── ALERT ─────────────────────────────────────────────────────────────────────
static void draw_alert(void){
    for(int y=0;y<OLED_H;y+=2) for(int x=(y/2)%2;x<OLED_W;x+=2) px(x,y,false);
    rect_fill(14,14,113,50); rect_outline(14,14,113,50); rect_outline(15,15,112,49);
    switch(g_alert){
    case AL_WATER:    blit(SPR_DROP,8,8,52,18); text_c("DRINK WATER!",28); text_c("STAY HYDRATED",38); break;
    case AL_EXERCISE: blit(SPR_BOLT,8,8,52,18); text_c("TAKE A BREAK!",28); text_c("TIME TO MOVE!",38); break;
    case AL_HUNGER:   blit(SPR_BUG,8,8,52,18);  text_c("IM HUNGRY!",28);   text_c("FEED ME!",38); break;
    }
}

// ── DIARY sparkline ───────────────────────────────────────────────────────────
static DiaryEntry diary_buf[128];
static int        diary_count = 0;

static void diary_enter(void) {
    if (!g_flash_ok) return;
    diary_count = flash_diary_read_last(diary_buf, 128, g_save.diary_idx);
    g_state = ST_DIARY;
}

static void draw_diary(void) {
    text("MOOD HISTORY",14,0);
    if (diary_count < 2) { text_c("NOT ENOUGH DATA",28); return; }

    // Draw axes
    hline(8, OLED_W-2, 55);
    vline(8, 9, 55);

    // Four sparklines stacked: happiness(top), hunger, hydration, clean
    static const uint8_t *icons[] = {SPR_HEART, SPR_BUG, SPR_DROP, SPR_STAR};
    int8_t *fields[] = {NULL,NULL,NULL,NULL}; // resolved per entry below

    // Draw each stat as a dot row
    int plot_w = OLED_W - 12;
    int n = diary_count;
    for (int i = 0; i < n; i++) {
        int xi = 9 + i * plot_w / n;
        // happiness → row 10-19, hunger → 20-29, hydration → 30-39, clean → 40-49
        int hap_y  = 54 - diary_buf[i].happiness  * 2;
        int hun_y  = 54 - diary_buf[i].hunger      * 2;
        int hyd_y  = 54 - diary_buf[i].hydration   * 2;
        int cln_y  = 54 - diary_buf[i].clean       * 2;
        px(xi, hap_y, true);
        px(xi, hun_y+1, true);
        px(xi, hyd_y+2, true);  // slight offsets to separate overlapping dots
        px(xi, cln_y+3, true);
    }
    // Legend bottom-right
    blit(SPR_HEART,8,8,88,56);
    blit(SPR_BUG,  8,8,98,56);
    blit(SPR_DROP, 8,8,108,56);
    blit(SPR_STAR, 8,8,118,56);
    (void)icons; (void)fields; // suppress unused warning

    text("B:BACK",0,57);
    textf(0,9,"ENTRIES:%d",diary_count);
}

// ── NAME ENTRY ────────────────────────────────────────────────────────────────
// A cycles char up, C cycles char down, B confirms letter / long-B deletes last
#define NAME_MAX 8
static int name_pos  = 0;   // cursor column (0..NAME_MAX-1)
static int name_chr  = 0;   // current char index in alphabet

static const char NAME_CHARS[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 ";
#define NAME_CHARS_N (int)(sizeof(NAME_CHARS)-1)

static void name_init(void) {
    name_pos = 0;
    name_chr = 0;
    memset(bird_name, 0, sizeof(bird_name));
}

static void draw_name(void) {
    text_c("NAME YOUR BIRD", 0);
    hline(0, OLED_W-1, 9);

    // Each cell 7 px wide, NAME_MAX cells centred
    int nx = (OLED_W - NAME_MAX*7) / 2;
    for (int i = 0; i < NAME_MAX; i++) {
        int bx = nx + i*7;
        if (i < name_pos) {
            // confirmed letter
            textf(bx, 14, "%c", bird_name[i]);
        } else if (i == name_pos) {
            // blinking cursor with candidate char
            bool blink = (g_frame/8) % 2;
            if (blink) rect_fill(bx, 13, bx+5, 22);
            char cc = NAME_CHARS[name_chr];
            const uint8_t *col = FONT[(uint8_t)cc];
            for (int ci = 0; ci < 5; ci++) {
                uint8_t b = col[ci];
                for (int r = 0; r < 8; r++) {
                    bool on = (b >> r) & 1;
                    px(bx+ci, 13+r, blink ? !on : on);
                }
            }
        } else {
            hline(bx, bx+5, 22); // empty underline
        }
    }

    text("A:+ C:- B:SET", 14, 27);
    text("HOLD-B:DEL", 29, 37);
    text("A+C:DONE", 40, 47);
    if (g_save.sessions <= 1) text_c("FIRST BOOT!", 56);
}

// ── PIXEL EDITOR ─────────────────────────────────────────────────────────────
// 16×16 grid, cells 6px wide × 4px tall in left 96px column.
// Right 26px panel: 1:1 sprite preview.
// A = cursor right (wraps rows), C = cursor left, B = toggle pixel
// Hold B 1.5 s = save & exit, Hold A+C = discard & exit
static uint8_t  px_buf[32];   // working sprite (row-major MSB-first)
static int      px_cur = 0;   // cursor 0..255

#define PXE_X   4             // left margin of grid
#define PXE_CW  6             // cell width (5px + 1px gap)
#define PXE_CH  4             // cell height (4px, no gap)
#define PXE_PRV 110           // x-start of preview panel

static bool px_get(int row, int col) {
    return (px_buf[row*2 + col/8] >> (7 - col%8)) & 1;
}
static void px_set(int row, int col, bool on) {
    uint8_t *b = &px_buf[row*2 + col/8];
    uint8_t  m = 1 << (7 - col%8);
    if (on) *b |= m; else *b &= ~m;
}

static void pixel_editor_init(void) {
    // Start from custom sprite if we have one, else current stage idle
    if (g_has_custom) memcpy(px_buf, g_custom_spr, 32);
    else              memcpy(px_buf, STAGE_SPR[g_life_stage].idle, 32);
    px_cur = 0;
}

static void draw_pixel_editor(void) {
    int gy = px_cur / 16, gx = px_cur % 16;

    // Grid
    for (int r = 0; r < 16; r++) {
        for (int c = 0; c < 16; c++) {
            int x1 = PXE_X + c * PXE_CW;
            int y1 = r * PXE_CH;
            int x2 = x1 + PXE_CW - 2;   // 5px wide cell
            int y2 = y1 + PXE_CH - 1;
            bool filled = px_get(r, c);
            bool cursor = (r == gy && c == gx);
            bool blink  = (g_frame / 6) % 2;

            if (cursor) {
                // Invert: filled cell shown empty, empty shown filled
                if (blink) {
                    if (filled) rect_outline(x1,y1,x2,y2);
                    else        rect_fill(x1,y1,x2,y2);
                } else {
                    if (filled) rect_fill(x1,y1,x2,y2);
                    else        rect_outline(x1,y1,x2,y2);
                }
            } else {
                if (filled)       rect_fill(x1,y1,x2,y2);
                else if (r%4==0 && c%4==0) px(x1,y1,true); // faint dot grid
            }
        }
    }

    // Separator
    vline(PXE_X + 16*PXE_CW + 1, 0, OLED_H-1);

    // 1:1 preview
    blit(px_buf, 16, 16, PXE_PRV, 24);
    rect_outline(PXE_PRV-1, 23, PXE_PRV+16, 40);

    // Cursor position
    textf(PXE_PRV, 0, "%02d,%02d", gx, gy);

    // Save indicator
    if (g_has_custom) {
        blit(SPR_STAR, 8, 8, PXE_PRV+4, 47);
    }
}

// ── Wellness alerts ───────────────────────────────────────────────────────────
static void check_alerts(void){
    if(g_state==ST_ALERT){if(g_frame>=g_alert_end) g_state=ST_MAIN; return;}
    if(g_state!=ST_MAIN) return;
    if(g_frame-g_water_t>=WATER_ALERT_FRAMES){
        g_water_t=g_frame; g_alert=AL_WATER; g_alert_end=g_frame+ALERT_FRAMES; g_state=ST_ALERT; return;
    }
    if(g_frame-g_exer_t>=EXER_ALERT_FRAMES){
        g_exer_t=g_frame; g_alert=AL_EXERCISE; g_alert_end=g_frame+ALERT_FRAMES; g_state=ST_ALERT; return;
    }
    if(pet_hunger<=1){g_alert=AL_HUNGER; g_alert_end=g_frame+ALERT_FRAMES; g_state=ST_ALERT;}
}

// ── OTA: hold A+B+C for 5 s ──────────────────────────────────────────────────
static void check_ota(void) {
    if (bA.held && bB.held && bC.held) {
        if (bA.held_frames >= OTA_HOLD_FRAMES) {
            // Show USB icon briefly then jump to bootloader
            memset(fb, 0, sizeof(fb));
            blit(SPR_USB, 8,8, 60,28);
            text_c("USB MODE", 40);
            oled_flush();
            sleep_ms(500);
            save_to_flash(); // persist state before jumping
            reset_usb_boot(0, 0); // never returns
        }
        // Show progress bar while holding
        int progress = (int)(bA.held_frames * 128 / OTA_HOLD_FRAMES);
        hline(0, progress, OLED_H-1);
    }
}

// ── B held on main → diary  |  C held → rename  |  A held → pixel editor ─────
static void check_diary_hold(void) {
    if (g_state != ST_MAIN) return;
    if (bB.held_frames == 50) diary_enter();      // 2 s hold B → diary
    if (bC.held_frames == 50) {                   // 2 s hold C → rename
        name_init();
        g_state = ST_NAME;
    }
    if (bA.held_frames == 50 && !bB.held && !bC.held) { // 2 s hold A → pixel editor
        pixel_editor_init();
        g_state = ST_PIXEL;
    }
}

// ── Main ──────────────────────────────────────────────────────────────────────
int main(void) {
    stdio_init_all();
    srand(12345);

    // Buttons active-HIGH, pull-down
    static const uint pins[] = {BTN_A, BTN_B, BTN_C};
    for (int i=0;i<3;i++){
        gpio_init(pins[i]); gpio_set_dir(pins[i],GPIO_IN); gpio_pull_down(pins[i]);
    }

    oled_init();

    // Splash
    text_c("FLUTTER PET", 16);
    text_c("v0.3", 26);
    text_c("LOADING...", 36);
    oled_flush();

    // Init flash + load save
    g_flash_ok = flash_init();
    if (g_flash_ok && flash_save_load(&g_save)) {
        pet_hunger    = g_save.hunger;
        pet_hydration = g_save.hydration;
        pet_happiness = g_save.happiness;
        pet_clean     = g_save.clean;
        hi_feed          = g_save.hi_feed;
        hi_flap          = g_save.hi_flap;
        g_lifetime_base  = g_save.lifetime_frames;
        g_life_stage     = compute_stage(g_lifetime_base);
        if (g_save.bird_name[0] != '\0')
            strncpy(bird_name, g_save.bird_name, sizeof(bird_name)-1);
        g_save.sessions++;
        save_to_flash();
    } else {
        // First boot or corrupted save — start fresh, enter name screen
        memset(&g_save, 0, sizeof(g_save));
        g_save.sessions = 1;
        strncpy(bird_name, "FLUTTER", sizeof(bird_name)-1);
        if (g_flash_ok) save_to_flash();
        g_state = ST_NAME;
    }

    // Load custom sprite
    g_has_custom = flash_custom_sprite_load(g_custom_spr);

    // Show loaded name + stage on splash
    memset(fb, 0, sizeof(fb));
    text_c("FLUTTER PET", 10);
    text_c("v0.3", 20);
    text_c(bird_name, 30);
    text_c(STAGE_NAME[g_life_stage], 39);
    blit(STAGE_SPR[g_life_stage].idle, 16,16, 56, 46);
    oled_flush();
    sleep_ms(1200);

    uint32_t g_decay_last_diary = 0;

    while (true) {
        uint32_t t0 = time_us_32();

        btn_update(&bA, BTN_A);
        btn_update(&bB, BTN_B);
        btn_update(&bC, BTN_C);

        // Stat decay
        if (g_frame - g_decay_t >= STAT_DECAY_FRAMES) {
            g_decay_t = g_frame;
            pet_hunger    = clamp5(pet_hunger    - 1);
            pet_hydration = clamp5(pet_hydration - 1);
            pet_happiness = clamp5(pet_happiness - 1);
            pet_clean     = clamp5(pet_clean     - 1);

            // Diary logging (every DIARY_LOG_EVERY decays)
            g_decay_last_diary++;
            if (g_flash_ok && g_decay_last_diary >= DIARY_LOG_EVERY) {
                g_decay_last_diary = 0;
                DiaryEntry e = {
                    (uint8_t)pet_hunger, (uint8_t)pet_hydration,
                    (uint8_t)pet_happiness, (uint8_t)pet_clean,
                    g_frame
                };
                uint32_t didx = g_save.diary_idx;
                flash_diary_append(&e, &didx);
                g_save.diary_idx = didx;
                // Save updated diary cursor without full stat save
                g_save.hunger=pet_hunger; g_save.hydration=pet_hydration;
                g_save.happiness=pet_happiness; g_save.clean=pet_clean;
                save_to_flash();
            }
        }

        check_alerts();
        check_diary_hold();
        g_scroll = (g_scroll+1)%6;

        memset(fb, 0, sizeof(fb));

        // OTA bar drawn last (overlays everything)
        switch(g_state) {
        case ST_MAIN:
            draw_main();
            if (bA.edge) g_menu=(g_menu+2)%3;
            if (bC.edge) g_menu=(g_menu+1)%3;
            if (bB.edge) {
                switch(g_menu){
                case 0: feed_init();   g_state=ST_FEED;   break;
                case 1: flappy_init(); g_state=ST_FLAPPY; break;
                case 2: clean_init();  g_state=ST_CLEAN;  break;
                }
            }
            break;
        case ST_FEED:
            feed_update(bA.edge||bA.held, bC.edge||bC.held);
            draw_feed();
            if (bB.edge) { save_to_flash(); g_state=ST_MAIN; }
            break;
        case ST_FLAPPY:
            flappy_update(bA.edge);
            draw_flappy();
            if (!fl_alive) {
                if (bA.edge) flappy_init();
                if (bB.edge) { g_exer_t=g_frame; save_to_flash(); g_state=ST_MAIN; }
            }
            break;
        case ST_CLEAN:
            clean_update(bA.edge, bB.edge);
            draw_clean();
            if (bC.edge) { save_to_flash(); g_state=ST_MAIN; }
            break;
        case ST_ALERT:
            draw_main(); draw_alert();
            if (bA.edge||bB.edge||bC.edge){ g_state=ST_MAIN; g_alert_end=0; }
            break;
        case ST_DIARY:
            draw_diary();
            if (bB.edge) g_state=ST_MAIN;
            break;
        case ST_PIXEL:
            draw_pixel_editor();
            // A → right, C → left
            if (bA.edge) px_cur = (px_cur + 1)   & 0xFF;
            if (bC.edge) px_cur = (px_cur + 255)  & 0xFF;
            // B → toggle pixel
            if (bB.edge) {
                int r = px_cur/16, c = px_cur%16;
                px_set(r, c, !px_get(r, c));
            }
            // Hold B 1.5 s → save & exit
            if (bB.held_frames == 38) {
                flash_custom_sprite_save(px_buf);
                memcpy(g_custom_spr, px_buf, 32);
                g_has_custom = true;
                g_state = ST_MAIN;
            }
            // Hold A+C → discard & exit
            if (bA.held && bC.held &&
                bA.held_frames >= 20 && bC.held_frames >= 20)
                g_state = ST_MAIN;
            break;
        case ST_NAME:
            draw_name();
            // A → cycle char up
            if (bA.edge) name_chr = (name_chr + 1) % NAME_CHARS_N;
            // C → cycle char down
            if (bC.edge) name_chr = (name_chr + NAME_CHARS_N - 1) % NAME_CHARS_N;
            // B → confirm letter
            if (bB.edge && name_pos < NAME_MAX) {
                bird_name[name_pos] = NAME_CHARS[name_chr];
                name_pos++;
                name_chr = 0;
                if (name_pos >= NAME_MAX) {
                    // Auto-done at max length
                    bird_name[NAME_MAX] = '\0';
                    save_to_flash(); g_state = ST_MAIN;
                }
            }
            // Hold B → delete last char
            if (bB.held_frames == 30 && name_pos > 0) {
                name_pos--;
                bird_name[name_pos] = '\0';
                name_chr = 0;
            }
            // A+C held together → done
            if (bA.held && bC.held && bA.held_frames >= 20) {
                if (name_pos == 0) { strncpy(bird_name,"FLUTTER",sizeof(bird_name)-1); }
                bird_name[name_pos] = '\0';
                save_to_flash(); g_state = ST_MAIN;
            }
            break;
        }

        check_ota();

        oled_flush();
        g_frame++;

        uint32_t el=(time_us_32()-t0)/1000;
        if(el<FRAME_MS) sleep_ms(FRAME_MS-el);
    }
}
