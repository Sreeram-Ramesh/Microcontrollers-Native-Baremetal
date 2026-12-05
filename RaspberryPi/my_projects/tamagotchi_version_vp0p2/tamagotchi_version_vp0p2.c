// Flutter Pet — v0.2
// RP2040 Zero · SH1106/SSD1306 128x64 · Buttons GP2(A) GP3(B) GP4(C)
// Buttons: active-HIGH (pulled to GND, press connects 3.3V → gpio_pull_down)
// I2C1: SDA=GP14, SCL=GP15
//
// What's new in v0.2:
//   - Pet stats (hunger, hydration, happiness, cleanliness) with time-based decay
//   - Mood-reactive idle bird on main screen (happy / hungry / sad / dirty)
//   - Animated stat bars with pixel-art fill
//   - Proper edge-triggered debounce (no more sleep_ms hacks)
//   - Feed: bird moves left/right, food variety, catch awards hunger
//   - Flappy: game-over screen, A restarts, score → happiness bonus
//   - Clean: interactive A=wash / B=drink with bubble/splash animation
//   - Wellness alert popups (water timer, exercise timer, hunger check)
//   - Parallax scrolling ground on all screens
//   - Full uppercase A-Z + 0-9 + punctuation font

#include "pico/stdlib.h"
#include "hardware/i2c.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

// ── Hardware ──────────────────────────────────────────────────────────────────
#define I2C_PORT  i2c1
#define PIN_SDA   14
#define PIN_SCL   15
#define OLED_ADDR 0x3C
#define OLED_W    128
#define OLED_H    64
#define PAGES     8

#define BTN_A  2   // Left / Action / Flap
#define BTN_B  3   // Middle / Select / Drink
#define BTN_C  4   // Right / Back / Wash  ← note: C is now Right too

// ── Timing ────────────────────────────────────────────────────────────────────
#define FRAME_MS           40       // 25 fps
#define STAT_DECAY_FRAMES  500      // every 500 frames (~20 s) stats drop 1
#define WATER_ALERT_FRAMES 30000    // ~20 min  (30000 * 40ms)
#define EXER_ALERT_FRAMES  67500    // ~45 min
#define ALERT_FRAMES       75       // show alert 3 s

// ── States ────────────────────────────────────────────────────────────────────
typedef enum { ST_MAIN, ST_FEED, ST_FLAPPY, ST_CLEAN, ST_ALERT } State;
typedef enum { AL_WATER, AL_EXERCISE, AL_HUNGER } AlertKind;

// ── Framebuffer ───────────────────────────────────────────────────────────────
static uint8_t fb[OLED_W * PAGES];

static inline void px(int x, int y, bool on) {
    if ((unsigned)x >= OLED_W || (unsigned)y >= OLED_H) return;
    uint8_t *b = &fb[y/8 * OLED_W + x];
    if (on) *b |=  (1 << (y & 7));
    else    *b &= ~(1 << (y & 7));
}

static void hline(int x1, int x2, int y) { for (int x=x1;x<=x2;x++) px(x,y,true); }
static void vline(int x, int y1, int y2) { for (int y=y1;y<=y2;y++) px(x,y,true); }

static void rect_fill(int x1,int y1,int x2,int y2) {
    for (int y=y1;y<=y2;y++) hline(x1,x2,y);
}
static void rect_outline(int x1,int y1,int x2,int y2) {
    hline(x1,x2,y1); hline(x1,x2,y2);
    vline(x1,y1,y2); vline(x2,y1,y2);
}

// Sprite blit: row-major MSB-first (same format as v0.1 bitmaps)
static void blit(const uint8_t *spr, int w, int h, int ox, int oy) {
    int stride = (w+7)/8;
    for (int y=0;y<h;y++)
        for (int x=0;x<w;x++) {
            int bi = y*stride + x/8, bit = 7-(x%8);
            if ((spr[bi]>>bit)&1) px(ox+x,oy+y,true);
        }
}

// ── OLED driver ───────────────────────────────────────────────────────────────
static void oled_cmd(uint8_t c) {
    uint8_t b[2]={0x00,c};
    i2c_write_blocking(I2C_PORT,OLED_ADDR,b,2,false);
}

static void oled_init(void) {
    i2c_init(I2C_PORT,400000);
    gpio_set_function(PIN_SDA,GPIO_FUNC_I2C);
    gpio_set_function(PIN_SCL,GPIO_FUNC_I2C);
    gpio_pull_up(PIN_SDA); gpio_pull_up(PIN_SCL);
    sleep_ms(10);
    uint8_t seq[]={0xAE,0xD5,0x80,0xA8,63,0xD3,0x00,0x40,
                   0x8D,0x14,0xA1,0xC8,0xDA,0x12,0x81,0xCF,
                   0xA4,0xA6,0xAF};
    for (int i=0;i<(int)sizeof(seq);i++) oled_cmd(seq[i]);
}

static void oled_flush(void) {
    uint8_t buf[OLED_W+1]; buf[0]=0x40;
    for (int p=0;p<PAGES;p++) {
        oled_cmd(0xB0+p); oled_cmd(0x02); oled_cmd(0x10);
        memcpy(buf+1,&fb[p*OLED_W],OLED_W);
        i2c_write_blocking(I2C_PORT,OLED_ADDR,buf,OLED_W+1,false);
    }
}

// ── Font 5×8 (column-major, LSB=top) — full A-Z 0-9 + symbols ───────────────
static const uint8_t FONT[][5] = {
    [' ']={0x00,0x00,0x00,0x00,0x00},
    ['!']={0x00,0x00,0x5F,0x00,0x00},
    [':']={0x00,0x36,0x36,0x00,0x00},
    ['-']={0x08,0x08,0x08,0x08,0x08},
    ['/']={0x20,0x10,0x08,0x04,0x02},
    ['<']={0x08,0x14,0x22,0x41,0x00},
    ['>']={0x00,0x41,0x22,0x14,0x08},
    ['0']={0x3E,0x51,0x49,0x45,0x3E},
    ['1']={0x00,0x42,0x7F,0x40,0x00},
    ['2']={0x42,0x61,0x51,0x49,0x46},
    ['3']={0x21,0x41,0x45,0x4B,0x31},
    ['4']={0x18,0x14,0x12,0x7F,0x10},
    ['5']={0x27,0x45,0x45,0x45,0x39},
    ['6']={0x3C,0x4A,0x49,0x49,0x30},
    ['7']={0x01,0x71,0x09,0x05,0x03},
    ['8']={0x36,0x49,0x49,0x49,0x36},
    ['9']={0x06,0x49,0x49,0x29,0x1E},
    ['A']={0x7C,0x12,0x11,0x12,0x7C},
    ['B']={0x7F,0x49,0x49,0x49,0x36},
    ['C']={0x3E,0x41,0x41,0x41,0x22},
    ['D']={0x7F,0x41,0x41,0x22,0x1C},
    ['E']={0x7F,0x49,0x49,0x49,0x41},
    ['F']={0x7F,0x09,0x09,0x09,0x01},
    ['G']={0x3E,0x41,0x49,0x49,0x7A},
    ['H']={0x7F,0x08,0x08,0x08,0x7F},
    ['I']={0x00,0x41,0x7F,0x41,0x00},
    ['J']={0x20,0x40,0x41,0x3F,0x01},
    ['K']={0x7F,0x08,0x14,0x22,0x41},
    ['L']={0x7F,0x40,0x40,0x40,0x40},
    ['M']={0x7F,0x02,0x04,0x02,0x7F},
    ['N']={0x7F,0x04,0x08,0x10,0x7F},
    ['O']={0x3E,0x41,0x41,0x41,0x3E},
    ['P']={0x7F,0x09,0x09,0x09,0x06},
    ['Q']={0x3E,0x41,0x51,0x21,0x5E},
    ['R']={0x7F,0x09,0x19,0x29,0x46},
    ['S']={0x26,0x49,0x49,0x49,0x32},
    ['T']={0x01,0x01,0x7F,0x01,0x01},
    ['U']={0x3F,0x40,0x40,0x40,0x3F},
    ['V']={0x1F,0x20,0x40,0x20,0x1F},
    ['W']={0x3F,0x40,0x38,0x40,0x3F},
    ['X']={0x63,0x14,0x08,0x14,0x63},
    ['Y']={0x07,0x08,0x70,0x08,0x07},
    ['Z']={0x61,0x51,0x49,0x45,0x43},
};

static void text(const char *s, int x, int y) {
    for (; *s; s++, x+=6) {
        uint8_t c = (uint8_t)*s;
        if (c >= 'a' && c <= 'z') c -= 32; // lowercase → upper
        const uint8_t *col = FONT[c];
        for (int i=0;i<5;i++) {
            uint8_t b = col[i];
            for (int r=0;r<8;r++)
                if ((b>>r)&1) px(x+i,y+r,true);
        }
    }
}

static void text_centered(const char *s, int y) {
    text(s, (OLED_W - (int)strlen(s)*6)/2, y);
}

// ── Sprites ───────────────────────────────────────────────────────────────────
// Keeping v0.1's sprites, adding mood variants + food variety

// Bird idle (wings mid)
static const uint8_t SPR_IDLE[] = {
	0x00,0x00, 0x07,0xC0, 0x0F,0xE0, 0x1F,0xF0, 
	0x1B,0xF0, 0x13,0xF0, 0x1F,0xFC, 0x3F,0xF0, 
	0x7F,0xF0, 0x67,0xF0, 0x67,0xF0, 0x7F,0xE0, 
	0x3F,0xC0, 0x3F,0x00, 0x60,0x00, 0x00,0x00
};

// Bird flap-up (wings raised)
static const uint8_t SPR_FLAP[] = {
	0x00,0x00, 0x07,0xC0, 0x0F,0xE0, 0x1F,0xF0, 
	0x1B,0xF0, 0x13,0xF0, 0x1F,0xFC, 0x7F,0xF0, 
	0xFF,0xF0, 0x3F,0xF0, 0x27,0xF0, 0x3F,0xE0, 
	0x1F,0xC0, 0x1F,0x00, 0x60,0x00, 0x00,0x00
};

// Sad bird (drooped wings, tiny frown pixel)
static const uint8_t SPR_SAD[]  = {
	0x00,0x00, 0x07,0xC0, 0x0F,0xE0, 0x1F,0xF0, 
	0x1F,0xF0, 0x15,0x70, 0x1F,0xE0, 0x1F,0xE0, 
	0x3F,0xE0, 0x33,0xE0, 0x33,0xE0, 0x3F,0x80, 
	0x1F,0x80, 0x1E,0x00, 0x30,0x00, 0x00,0x00
};

// Happy bird (open beak + sparkle wings)
static const uint8_t SPR_HAPPY[]= {
	0x00,0x00, 0x07,0xC0, 0x0F,0xE0, 0x1F,0xF0, 
	0x19,0xF0, 0x11,0xF0, 0x1F,0xFE, 0x3F,0xFC, 
	0x7F,0xF8, 0x67,0xF0, 0x67,0xF0, 0x7F,0xE0, 
	0x3F,0xC0, 0x3F,0x00, 0x60,0x00, 0x00,0x00
};

// 8×8 food sprites
static const uint8_t SPR_BUG[]   = {0x24,0x66,0xBD,0xFF,0xFF,0xBD,0x42,0x00};
static const uint8_t SPR_SEED[]  = {0x00,0x18,0x3C,0x7E,0x7E,0x3C,0x18,0x00};
static const uint8_t SPR_WORM[]  = {0x14,0x2A,0x55,0xAA,0x55,0x2A,0x14,0x00};

// 8×8 UI icons
static const uint8_t SPR_DROP[]  = {0x04,0x0E,0x1F,0x3F,0x3F,0x3F,0x1E,0x00};
static const uint8_t SPR_STAR[]  = {0x08,0x49,0x2A,0x1C,0x1C,0x2A,0x49,0x08};
static const uint8_t SPR_HEART[] = {0x00,0x36,0x7F,0x7F,0x3E,0x1C,0x08,0x00};
static const uint8_t SPR_BOLT[]  = {0x06,0x0C,0x18,0x7E,0x7E,0x0C,0x18,0x00};
static const uint8_t SPR_BUBBLE[]= {0x3C,0x42,0x81,0x99,0x81,0x42,0x3C,0x00};
static const uint8_t SPR_NOTE[]  = {0x1C,0x1E,0x1A,0x18,0x78,0xF8,0x70,0x00};

// ── Button debounce ───────────────────────────────────────────────────────────
typedef struct { bool prev; bool edge; } Btn;
static Btn bA, bB, bC;

static void btn_update(Btn *b, uint pin) {
    bool now = gpio_get(pin); // active-HIGH
    b->edge = (now && !b->prev);
    b->prev = now;
}

// ── Pet stats ─────────────────────────────────────────────────────────────────
static int8_t pet_hunger    = 4;
static int8_t pet_hydration = 4;
static int8_t pet_happiness = 4;
static int8_t pet_clean     = 4;

static inline int8_t clamped(int v) { return v<0?0:v>5?5:v; }

// ── Game globals ─────────────────────────────────────────────────────────────
static State   g_state    = ST_MAIN;
static uint32_t g_frame   = 0;  // master frame counter
static int     g_menu     = 0;  // 0=FEED 1=PLAY 2=CLEAN
static uint32_t g_decay_t = 0;
static uint32_t g_water_t = 0;
static uint32_t g_exer_t  = 0;
static AlertKind g_alert;
static uint32_t  g_alert_end = 0;
static int     g_scroll   = 0;  // ground scroll offset

// ── Stat bar ──────────────────────────────────────────────────────────────────
// Draws icon (8×8) + segmented bar (5 pips)  at (x, y)
static void stat_bar(const uint8_t *icon, int8_t val, int x, int y) {
    blit(icon, 8, 8, x, y);
    x += 10;
    for (int i=0;i<5;i++) {
        int bx = x + i*5;
        rect_outline(bx, y+1, bx+3, y+6);
        if (i < val) rect_fill(bx+1, y+2, bx+2, y+5);
    }
}

// ── Ground scrolling ─────────────────────────────────────────────────────────
static void draw_ground(int y) {
    hline(0, OLED_W-1, y);
    // dashed second line
    for (int x=0; x<OLED_W; x+=6) {
        int dx = ((x + g_scroll) % OLED_W);
        px(dx, y+1, true); px((dx+1)%OLED_W, y+1, true);
    }
}

// ── MAIN screen ──────────────────────────────────────────────────────────────
static void draw_main(void) {
    // Mood-reactive bird (centred top half)
    const uint8_t *spr = SPR_IDLE;
    int bob = (g_frame/8)%2; // gentle bob
    if (pet_happiness >= 4)  spr = ((g_frame/6)%2) ? SPR_FLAP : SPR_HAPPY;
    else if (pet_hunger <= 1) spr = SPR_SAD;
    else if (pet_happiness <= 1) spr = SPR_SAD;
    blit(spr, 16, 16, 56, 14 + bob);

    // Music note when happy
    if (pet_happiness >= 4 && (g_frame/12)%4 < 2)
        blit(SPR_NOTE, 8, 8, 76, 12);

    // Ground
    draw_ground(33);

    // Stat bars — 2×2 grid below ground
    stat_bar(SPR_DROP,  pet_hydration, 0,  38);
    stat_bar(SPR_HEART, pet_happiness, 64, 38);
    stat_bar(SPR_BUG,   pet_hunger,    0,  51);
    stat_bar(SPR_STAR,  pet_clean,     64, 51);

    // Separator line
    vline(62, 36, 63);

    // Menu tabs at very bottom  [FEED] [PLAY] [WASH]
    static const char *tabs[] = {"FEED","PLAY","WASH"};
    for (int i=0;i<3;i++) {
        int tx = 4 + i*43;
        if (i == g_menu) {
            rect_fill(tx-2, 0, tx+23, 10);
            // invert text — draw in "erase" mode by XOR trick:
            // instead, fill background then draw text on top
            // (we already filled, text will appear as gaps)
            // draw using px clear
            for (int cx=tx;cx<tx+20;cx+=6) {
                uint8_t c = tabs[i][((cx-tx)/6)];
                if (c>='A'&&c<='Z') {
                    const uint8_t *col=FONT[c];
                    for (int ci=0;ci<5;ci++) {
                        uint8_t b=col[ci];
                        for (int r=0;r<8;r++)
                            if ((b>>r)&1) px(cx+ci,r+1,false);
                    }
                }
            }
        } else {
            text(tabs[i], tx, 1);
        }
    }
}

// ── FEED screen ──────────────────────────────────────────────────────────────
#define FEED_ITEMS 4
static struct { int x,y; bool on; int kind; } food[FEED_ITEMS];
static int feed_player_x;
static int feed_caught;
static int feed_missed;
static const uint8_t *FOODS[] = {SPR_BUG, SPR_SEED, SPR_WORM};

static void feed_init(void) {
    for (int i=0;i<FEED_ITEMS;i++) food[i].on=false;
    feed_player_x = 56;
    feed_caught = 0;
    feed_missed = 0;
}

static void feed_update(bool left, bool right) {
    // Move bird
    if (left  && feed_player_x > 4)         feed_player_x -= 4;
    if (right && feed_player_x < OLED_W-20) feed_player_x += 4;

    // Spawn
    if ((g_frame % 25) == 0) {
        for (int i=0;i<FEED_ITEMS;i++) {
            if (!food[i].on) {
                food[i].x = 4 + rand()%(OLED_W-12);
                food[i].y = 0;
                food[i].on = true;
                food[i].kind = rand()%3;
                break;
            }
        }
    }

    // Fall
    for (int i=0;i<FEED_ITEMS;i++) {
        if (!food[i].on) continue;
        food[i].y += 2;
        // Catch check (bird is at feed_player_x, y=46..62)
        if (food[i].y >= 44 &&
            food[i].x >= feed_player_x-4 &&
            food[i].x <= feed_player_x+16) {
            food[i].on = false;
            feed_caught++;
            pet_hunger = clamped(pet_hunger + 1);
        } else if (food[i].y > OLED_H) {
            food[i].on = false;
            feed_missed++;
        }
    }
}

static void draw_feed(void) {
    text("FEED", 51, 0);

    // Food items
    for (int i=0;i<FEED_ITEMS;i++)
        if (food[i].on) blit(FOODS[food[i].kind], 8,8, food[i].x, food[i].y);

    // Bird (flaps when catching)
    bool flap = false;
    for (int i=0;i<FEED_ITEMS;i++)
        if (food[i].on && food[i].y > 36 &&
            food[i].x >= feed_player_x-4 &&
            food[i].x <= feed_player_x+16) { flap=true; break; }
    blit(flap ? SPR_FLAP : SPR_IDLE, 16,16, feed_player_x, 46);

    draw_ground(62);

    char buf[16];
    snprintf(buf,sizeof(buf),"GOT %d",feed_caught);
    text(buf, 0, 0);

    // Hunger pip bar at right
    stat_bar(SPR_BUG, pet_hunger, 80, 0);

    text("A< C> B:BACK", 1, 55);
}

// ── FLAPPY screen ─────────────────────────────────────────────────────────────
#define NPIPES  3
#define PW      7
#define PG      20   // pipe gap height
#define PS      48   // pipe spacing
#define GND     53

static struct { int x, gy; } pipes[NPIPES];
static int   fl_y, fl_vy, fl_score;
static bool  fl_alive, fl_started;

static void flappy_init(void) {
    fl_y = 24; fl_vy = 0; fl_score = 0;
    fl_alive = true; fl_started = false;
    for (int i=0;i<NPIPES;i++) {
        pipes[i].x  = 64 + i*PS;
        pipes[i].gy = 10 + rand()%28;
    }
}

static void flappy_update(bool flap) {
    if (!fl_alive) return;
    if (!fl_started) { if (flap) fl_started=true; else return; }

    if (flap) fl_vy = -4;
    fl_vy = fl_vy < 5 ? fl_vy+1 : 5;
    fl_y += fl_vy;
    if (fl_y >= GND-10) { fl_y=GND-10; fl_alive=false; }
    if (fl_y < 0)       { fl_y=0; fl_vy=0; }

    for (int i=0;i<NPIPES;i++) {
        pipes[i].x -= 2;
        if (pipes[i].x < -PW) {
            pipes[i].x  = OLED_W + rand()%16;
            pipes[i].gy = 10 + rand()%28;
            fl_score++;
            pet_happiness = clamped(pet_happiness + (fl_score%5==0 ? 1 : 0));
        }
        // Collision: bird at x=24..32 y=fl_y+3..fl_y+7
        bool xhit = (pipes[i].x < 32) && (pipes[i].x+PW > 24);
        bool yhit = (fl_y+3 < pipes[i].gy) || (fl_y+7 > pipes[i].gy+PG);
        if (xhit && yhit) fl_alive=false;
    }
}

static void draw_flappy(void) {
    // Pipes
    for (int i=0;i<NPIPES;i++) {
        int px_=pipes[i].x, gy=pipes[i].gy;
        if (gy>0) rect_fill(px_,0,px_+PW-1,gy-1);
        rect_fill(px_,gy+PG,px_+PW-1,GND-1);
        // pipe caps
        hline(px_-1,px_+PW,gy-1);
        hline(px_-1,px_+PW,gy+PG);
    }
    // Bird
    blit((fl_vy < 0) ? SPR_FLAP : SPR_IDLE, 16,16, 20, fl_y);
    // Ground
    draw_ground(GND);
    // Score
    char buf[8]; snprintf(buf,sizeof(buf),"%d",fl_score);
    text(buf, OLED_W-12, 0);

    if (!fl_started) {
        text_centered("TAP A TO START", 26);
    }

    if (!fl_alive) {
        rect_fill(20,20,107,44);
        rect_outline(20,20,107,44);
        text_centered("GAME OVER", 23);
        char sc[16]; snprintf(sc,sizeof(sc),"SCORE: %d",fl_score);
        text_centered(sc, 31);
        text_centered("A:RETRY  B:BACK", 37);
    }
}

// ── CLEAN screen ──────────────────────────────────────────────────────────────
static int wash_anim = 0, drink_anim = 0;

static void clean_init(void) { wash_anim=0; drink_anim=0; }

static void clean_update(bool wash, bool drink) {
    if (wash)  { wash_anim=10; pet_clean     = clamped(pet_clean+1);     }
    if (drink) { drink_anim=10; pet_hydration = clamped(pet_hydration+1);
                 g_water_t = g_frame; }  // reset water reminder
    if (wash_anim  >0) wash_anim--;
    if (drink_anim >0) drink_anim--;
}

static void draw_clean(void) {
    text("WASH", 0, 0);
    text("DRINK", 86, 0);

    // Bird centre
    const uint8_t *spr = (wash_anim||drink_anim) ? SPR_HAPPY : SPR_IDLE;
    blit(spr, 16,16, 56, 20);

    // Wash bubbles (left side)
    if (wash_anim > 0) {
        int t = wash_anim;
        blit(SPR_BUBBLE,8,8,40-t,14);
        blit(SPR_BUBBLE,8,8,40-t,30);
        blit(SPR_BUBBLE,8,8,32,14-t/2);
    }
    // Drink drop (right side, falls toward bird)
    if (drink_anim > 0) {
        int t = 10 - drink_anim;
        blit(SPR_DROP,8,8,74,14+t*2);
    }

    // Idle sparkles
    if (!wash_anim && !drink_anim && (g_frame/10)%2)
        blit(SPR_STAR,8,8,52,8);

    draw_ground(42);

    // Stat bars
    stat_bar(SPR_STAR, pet_clean,     0,  47);
    stat_bar(SPR_DROP, pet_hydration, 64, 47);

    text("A:WASH  B:DRINK  C:BACK", 0, 57);
}

// ── ALERT popup ──────────────────────────────────────────────────────────────
static void draw_alert(void) {
    // Darken background with stipple
    for (int y=0;y<OLED_H;y+=2)
        for (int x=(y/2)%2;x<OLED_W;x+=2)
            px(x,y,false);

    rect_fill(14,14,113,50);
    rect_outline(14,14,113,50);
    rect_outline(15,15,112,49);

    switch(g_alert) {
    case AL_WATER:
        blit(SPR_DROP,8,8,52,18);
        text_centered("DRINK WATER!", 28);
        text_centered("STAY HYDRATED", 38);
        break;
    case AL_EXERCISE:
        blit(SPR_BOLT,8,8,52,18);
        text_centered("TAKE A BREAK!", 28);
        text_centered("TIME TO MOVE!", 38);
        break;
    case AL_HUNGER:
        blit(SPR_BUG,8,8,52,18);
        text_centered("IM HUNGRY!", 28);
        text_centered("FEED ME!", 38);
        break;
    }
}

// ── Wellness checks ───────────────────────────────────────────────────────────
static void check_alerts(void) {
    if (g_state == ST_ALERT) {
        if (g_frame >= g_alert_end) g_state = ST_MAIN;
        return;
    }
    if (g_state != ST_MAIN) return;

    if (g_frame - g_water_t >= WATER_ALERT_FRAMES) {
        g_water_t = g_frame;
        g_alert = AL_WATER;
        g_alert_end = g_frame + ALERT_FRAMES;
        g_state = ST_ALERT;
        return;
    }
    if (g_frame - g_exer_t >= EXER_ALERT_FRAMES) {
        g_exer_t = g_frame;
        g_alert = AL_EXERCISE;
        g_alert_end = g_frame + ALERT_FRAMES;
        g_state = ST_ALERT;
        return;
    }
    if (pet_hunger <= 1) {
        g_alert = AL_HUNGER;
        g_alert_end = g_frame + ALERT_FRAMES;
        g_state = ST_ALERT;
    }
}

// ── Main ──────────────────────────────────────────────────────────────────────
int main(void) {
    stdio_init_all();
    srand(12345);

    // Buttons: active-HIGH, internal pull-down
    static const uint btn_pins[] = {BTN_A, BTN_B, BTN_C};
    for (int i=0;i<3;i++) {
        gpio_init(btn_pins[i]); gpio_set_dir(btn_pins[i],GPIO_IN); gpio_pull_down(btn_pins[i]);
    }

    oled_init();

    while (true) {
        uint32_t t0 = time_us_32();

        // Button edges (run every frame for responsiveness)
        btn_update(&bA, BTN_A);
        btn_update(&bB, BTN_B);
        btn_update(&bC, BTN_C);

        // Stat decay
        if (g_frame - g_decay_t >= STAT_DECAY_FRAMES) {
            g_decay_t = g_frame;
            pet_hunger    = clamped(pet_hunger    - 1);
            pet_hydration = clamped(pet_hydration - 1);
            pet_happiness = clamped(pet_happiness - 1);
            pet_clean     = clamped(pet_clean     - 1);
        }

        check_alerts();
        g_scroll = (g_scroll + 1) % 6;

        memset(fb, 0, sizeof(fb));

        switch (g_state) {

        // ── MAIN ────────────────────────────────────────────────────────────
        case ST_MAIN:
            draw_main();
            if (bA.edge) g_menu = (g_menu+2)%3;       // left
            if (bC.edge) g_menu = (g_menu+1)%3;       // right
            if (bB.edge) {
                switch(g_menu) {
                case 0: feed_init();   g_state=ST_FEED;   break;
                case 1: flappy_init(); g_state=ST_FLAPPY; break;
                case 2: clean_init();  g_state=ST_CLEAN;  break;
                }
            }
            break;

        // ── FEED ────────────────────────────────────────────────────────────
        case ST_FEED:
            feed_update(bA.edge||bA.prev, bC.edge||bC.prev);
            draw_feed();
            if (bB.edge) g_state=ST_MAIN;
            break;

        // ── FLAPPY ──────────────────────────────────────────────────────────
        case ST_FLAPPY:
            flappy_update(bA.edge);
            draw_flappy();
            if (!fl_alive) {
                if (bA.edge) { flappy_init(); }
                if (bB.edge) { g_exer_t=g_frame; g_state=ST_MAIN; }
            }
            break;

        // ── CLEAN ───────────────────────────────────────────────────────────
        case ST_CLEAN:
            clean_update(bA.edge, bB.edge);
            draw_clean();
            if (bC.edge) g_state=ST_MAIN;
            break;

        // ── ALERT ───────────────────────────────────────────────────────────
        case ST_ALERT:
            draw_main();
            draw_alert();
            if (bA.edge||bB.edge||bC.edge) {
                g_state=ST_MAIN;
                g_alert_end=0;
            }
            break;
        }

        oled_flush();
        g_frame++;

        uint32_t elapsed = (time_us_32()-t0)/1000;
        if (elapsed < FRAME_MS) sleep_ms(FRAME_MS-elapsed);
    }
}
