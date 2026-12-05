#include "pico/stdlib.h"
#include "hardware/i2c.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

// Hardware Configuration
#define I2C_PORT i2c1
#define PIN_SDA 14
#define PIN_SCL 15
#define OLED_ADDR 0x3C

#define OLED_WIDTH 128
#define OLED_HEIGHT 64
#define OLED_PAGES (OLED_HEIGHT / 8)

#define BUTTON_1 2 // Left / Action 1
#define BUTTON_2 3 // Select / Action 2
#define BUTTON_3 4 // Right / Action 3

// Game & Menu States
typedef enum {
    STATE_MAIN_MENU = 0,
    STATE_GAME_FEED,
    STATE_GAME_PLAY,
    STATE_HYDRATE_CLEAN
} AppState;

uint8_t frame_buffer[OLED_WIDTH * OLED_PAGES];
AppState current_state = STATE_MAIN_MENU;
uint8_t menu_selection = 0; // 0: Feed, 1: Play, 2: Hydrate/Clean

// ----------------------------------------------------------------------------
// 8-BIT RETRO BITMAP DEFINITIONS (16x16 and 8x8 assets)
// ----------------------------------------------------------------------------

// Flutter Dash / Bird (16x16) Frame 1
const uint8_t bmp_bird_1[] = {
    0x00, 0x00, 0x07, 0xe0, 0x1f, 0xf8, 0x3c, 0x3c, 0x78, 0x1e, 0x71, 0xce, 0xe3, 0xc7, 0xe7, 0xe7,
    0xef, 0xf7, 0xff, 0xff, 0xfe, 0x7f, 0x7c, 0x3e, 0x3f, 0xfc, 0x1f, 0xf8, 0x07, 0xe0, 0x00, 0x00
};

// Flutter Dash / Bird (16x16) Frame 2 (Wings Flapping)
const uint8_t bmp_bird_2[] = {
    0x00, 0x00, 0x07, 0xe0, 0x1f, 0xf8, 0x3f, 0xfc, 0x7f, 0xfe, 0x71, 0xce, 0xe3, 0xc7, 0xe7, 0xe7,
    0xef, 0xf7, 0xff, 0xff, 0x7e, 0x7e, 0x3c, 0x3c, 0x1c, 0x38, 0x0f, 0xf0, 0x03, 0xc0, 0x00, 0x00
};

// Food / Bug (8x8)
const uint8_t bmp_bug[] = {
    0x24, 0x66, 0xbd, 0xff, 0xff, 0xbd, 0x42, 0x00
};

// Water Drop (16x16)
const uint8_t bmp_droplet[] = {
    0x00, 0x00, 0x01, 0x80, 0x03, 0xc0, 0x07, 0xe0, 0x0f, 0xf0, 0x1f, 0xf8, 0x1f, 0xf8, 0x3f, 0xfc,
    0x3f, 0xfc, 0x3f, 0xfc, 0x3f, 0xfc, 0x1f, 0xf8, 0x1f, 0xf8, 0x0f, 0xf0, 0x07, 0xe0, 0x00, 0x00
};

// Sparkling Clean / Star (8x8)
const uint8_t bmp_sparkle[] = {
    0x10, 0x10, 0x54, 0x38, 0x54, 0x10, 0x10, 0x00
};

// ----------------------------------------------------------------------------
// FONT DEFINITIONS
// ----------------------------------------------------------------------------
const uint8_t font[128][5] = {
    [' '] = {0x00, 0x00, 0x00, 0x00, 0x00},
    ['!'] = {0x00, 0x00, 0x5f, 0x00, 0x00},
    ['+'] = {0x08, 0x08, 0x3e, 0x08, 0x08},
    ['-'] = {0x08, 0x08, 0x08, 0x08, 0x08},
    ['0'] = {0x3e, 0x51, 0x49, 0x45, 0x3e},
    ['1'] = {0x00, 0x42, 0x7f, 0x40, 0x00},
    ['2'] = {0x42, 0x61, 0x51, 0x49, 0x46},
    ['3'] = {0x21, 0x41, 0x45, 0x4b, 0x31},
    ['4'] = {0x18, 0x14, 0x12, 0x7f, 0x10},
    ['5'] = {0x27, 0x45, 0x45, 0x45, 0x39},
    ['6'] = {0x3c, 0x4a, 0x49, 0x49, 0x30},
    ['7'] = {0x01, 0x71, 0x09, 0x05, 0x03},
    ['8'] = {0x36, 0x49, 0x49, 0x49, 0x36},
    ['9'] = {0x06, 0x49, 0x49, 0x29, 0x1e},
    ['A'] = {0x7c, 0x12, 0x12, 0x12, 0x7c},
    ['B'] = {0x7f, 0x49, 0x49, 0x49, 0x36},
    ['C'] = {0x3e, 0x41, 0x41, 0x41, 0x22},
    ['D'] = {0x7f, 0x41, 0x41, 0x22, 0x1c},
    ['E'] = {0x7f, 0x49, 0x49, 0x49, 0x41},
    ['F'] = {0x7f, 0x09, 0x09, 0x09, 0x01},
    ['G'] = {0x3e, 0x41, 0x49, 0x49, 0x7a},
    ['H'] = {0x7f, 0x08, 0x08, 0x08, 0x7f},
    ['I'] = {0x00, 0x41, 0x7f, 0x41, 0x00},
    ['L'] = {0x7f, 0x40, 0x40, 0x40, 0x40},
    ['N'] = {0x7f, 0x04, 0x08, 0x10, 0x7f},
    ['O'] = {0x3e, 0x41, 0x41, 0x41, 0x3e},
    ['P'] = {0x7f, 0x09, 0x09, 0x09, 0x06},
    ['R'] = {0x7f, 0x09, 0x19, 0x29, 0x46},
    ['S'] = {0x26, 0x49, 0x49, 0x49, 0x32},
    ['T'] = {0x01, 0x01, 0x7f, 0x01, 0x01},
    ['U'] = {0x3f, 0x40, 0x40, 0x40, 0x3f},
    ['V'] = {0x1f, 0x20, 0x40, 0x20, 0x1f},
    ['W'] = {0x3f, 0x40, 0x38, 0x40, 0x3f},
    ['Y'] = {0x07, 0x08, 0x70, 0x08, 0x07},
};

// ----------------------------------------------------------------------------
// OLED & DISPLAY FUNCTIONS
// ----------------------------------------------------------------------------

void oled_send_cmd(uint8_t cmd) {
    uint8_t buf[2] = {0x00, cmd};
    i2c_write_blocking(I2C_PORT, OLED_ADDR, buf, 2, false);
}

void oled_init(void) {
    oled_send_cmd(0xAE); oled_send_cmd(0xD5); oled_send_cmd(0x80); 
    oled_send_cmd(0xA8); oled_send_cmd(63);   oled_send_cmd(0xD3); 
    oled_send_cmd(0x00); oled_send_cmd(0x40); oled_send_cmd(0x8D); 
    oled_send_cmd(0x14); oled_send_cmd(0xA1); oled_send_cmd(0xC8); 
    oled_send_cmd(0xDA); oled_send_cmd(0x12); oled_send_cmd(0x81); 
    oled_send_cmd(0xCF); oled_send_cmd(0xA4); oled_send_cmd(0xA6); 
    oled_send_cmd(0xAF);
}

void oled_clear_buffer(void) {
    memset(frame_buffer, 0, sizeof(frame_buffer));
}

void oled_send_buffer(void) {
    uint8_t tx_buf[OLED_WIDTH + 1];
    tx_buf[0] = 0x40;
    for (uint8_t page = 0; page < OLED_PAGES; page++) {
        oled_send_cmd(0xB0 + page); 
        oled_send_cmd(0x02); // SH1106 offset adjustment
        oled_send_cmd(0x10);        
        memcpy(&tx_buf[1], &frame_buffer[page * OLED_WIDTH], OLED_WIDTH);
        i2c_write_blocking(I2C_PORT, OLED_ADDR, tx_buf, OLED_WIDTH + 1, false);
    }
}

void oled_draw_pixel(int x, int y, bool on) {
    if (x < 0 || x >= OLED_WIDTH || y < 0 || y >= OLED_HEIGHT) return;
    int page = y / 8;
    int bit = y % 8;
    int index = (page * OLED_WIDTH) + x;
    if (on) frame_buffer[index] |= (1 << bit);
    else frame_buffer[index] &= ~(1 << bit);
}

void oled_draw_rect(int x, int y, int w, int h, bool on) {
    for (int i = 0; i < w; i++) {
        oled_draw_pixel(x + i, y, on);
        oled_draw_pixel(x + i, y + h - 1, on);
    }
    for (int i = 0; i < h; i++) {
        oled_draw_pixel(x, y + i, on);
        oled_draw_pixel(x + w - 1, y + i, on);
    }
}

void oled_draw_bitmap(int x, int y, const uint8_t *bitmap, int width, int height) {
    int bytes_per_row = (width + 7) / 8;
    for (int j = 0; j < height; j++) {
        for (int i = 0; i < width; i++) {
            uint8_t byte = bitmap[j * bytes_per_row + (i / 8)];
            if (byte & (1 << (7 - (i % 8)))) {
                oled_draw_pixel(x + i, y + j, true);
            }
        }
    }
}

void oled_draw_char(int x, int y, char c) {
    for (int col = 0; col < 5; col++) {
        uint8_t line = font[(uint8_t)c][col];
        for (int row = 0; row < 8; row++) {
            if (line & (1 << row)) {
                oled_draw_pixel(x + col, y + row, true);
            }
        }
    }
}

void oled_draw_string(int x, int y, const char *str) {
    while (*str) {
        oled_draw_char(x, y, *str);
        x += 6;
        str++;
    }
}

void oled_draw_string_centered(int y, const char *str) {
    int len = strlen(str);
    int start_x = (OLED_WIDTH - (len * 6)) / 2;
    oled_draw_string(start_x, y, str);
}

// ----------------------------------------------------------------------------
// GAME LOGIC & SUB-ROUTINES
// ----------------------------------------------------------------------------

// 1. FEED GAME (Space Invaders Catcher)
void run_feed_game(bool b1, bool b2, bool b3) {
    static int player_x = 56;
    static int food_x = 30;
    static int food_y = 0;
    static int score = 0;

    if (b1 && player_x > 0) player_x -= 4;
    if (b3 && player_x < OLED_WIDTH - 16) player_x += 4;

    food_y += 2;
    if (food_y > OLED_HEIGHT) {
        food_y = 0;
        food_x = rand() % (OLED_WIDTH - 8);
    }

    // Catch Collision Check
    if (food_y >= 48 && food_x >= player_x - 4 && food_x <= player_x + 16) {
        score++;
        food_y = 0;
        food_x = rand() % (OLED_WIDTH - 8);
    }

    // Render Feed Game Screen
    oled_draw_bitmap(player_x, 48, bmp_bird_1, 16, 16);
    oled_draw_bitmap(food_x, food_y, bmp_bug, 8, 8);

    char score_str[10];
    snprintf(score_str, sizeof(score_str), "SCORE: %d", score);
    oled_draw_string(0, 0, score_str);

    if (b2) { // Exit game
        current_state = STATE_MAIN_MENU;
    }
}

// 2. PLAY GAME (Flappy Bird)
void run_play_game(bool b1, bool b2, bool b3) {
    static int bird_y = 24;
    static int velocity = 0;
    static int pipe_x = OLED_WIDTH;
    static int pipe_gap_y = 20;
    static int score = 0;

    if (b1 || b2 || b3) {
        velocity = -4; // Jump / Flap
    }

    velocity += 1; // Gravity
    bird_y += velocity;
    pipe_x -= 3;

    if (pipe_x < -10) {
        pipe_x = OLED_WIDTH;
        pipe_gap_y = 10 + (rand() % 30);
        score++;
    }

    // Boundaries & Collision
    if (bird_y < 0) bird_y = 0;
    if (bird_y > 48) {
        bird_y = 24; // Reset on death
        score = 0;
    }

    if (pipe_x < 24 && pipe_x > 0) {
        if (bird_y < pipe_gap_y || bird_y > pipe_gap_y + 24) {
            bird_y = 24; // Collision reset
            score = 0;
        }
    }

    // Draw Pipe Obstacles
    oled_draw_rect(pipe_x, 0, 8, pipe_gap_y, true);
    oled_draw_rect(pipe_x, pipe_gap_y + 28, 8, OLED_HEIGHT - (pipe_gap_y + 28), true);

    // Render Flappy Bird
    oled_draw_bitmap(8, bird_y, (velocity < 0) ? bmp_bird_2 : bmp_bird_1, 16, 16);

    char score_str[10];
    snprintf(score_str, sizeof(score_str), "%d", score);
    oled_draw_string(60, 0, score_str);
}

// 3. HYDRATE & CLEAN MODE
void run_hydrate_clean(bool b1, bool b2, bool b3) {
    static uint32_t timer = 0;
    timer++;

    int frame = (timer / 5) % 2;

    oled_draw_string_centered(4, "DRINK WATER!");
    
    // Animate Bird alongside dropping water droplets
    oled_draw_bitmap(40, 24, frame ? bmp_bird_1 : bmp_bird_2, 16, 16);
    oled_draw_bitmap(72, 24, bmp_droplet, 16, 16);

    if (frame) {
        oled_draw_bitmap(30, 20, bmp_sparkle, 8, 8);
        oled_draw_bitmap(90, 36, bmp_sparkle, 8, 8);
    }

    oled_draw_string_centered(52, "PRESS B2: DONE");

    if (b2) {
        current_state = STATE_MAIN_MENU;
    }
}

// ----------------------------------------------------------------------------
// MAIN LOOP & SYSTEM INITIALIZATION
// ----------------------------------------------------------------------------

int main() {
    stdio_init_all();

    i2c_init(I2C_PORT, 400 * 1000);
    gpio_set_function(PIN_SDA, GPIO_FUNC_I2C);
    gpio_set_function(PIN_SCL, GPIO_FUNC_I2C);
    gpio_pull_up(PIN_SDA);
    gpio_pull_up(PIN_SCL);

    oled_init();

    uint8_t buttons[] = {BUTTON_1, BUTTON_2, BUTTON_3};
    for (int i = 0; i < 3; i++) {
        gpio_init(buttons[i]);
        gpio_set_dir(buttons[i], GPIO_IN);
        gpio_pull_down(buttons[i]);
    }

    while (true) {
        // Read input switches
        bool b1 = gpio_get(BUTTON_1);
        bool b2 = gpio_get(BUTTON_2);
        bool b3 = gpio_get(BUTTON_3);

        oled_clear_buffer();

        switch (current_state) {
            case STATE_MAIN_MENU:
                if (b1) { menu_selection = (menu_selection + 2) % 3; sleep_ms(150); }
                if (b3) { menu_selection = (menu_selection + 1) % 3; sleep_ms(150); }
                if (b2) { 
                    current_state = (AppState)(menu_selection + 1); 
                    sleep_ms(150);
                    break;
                }

                oled_draw_string_centered(2, "FLUTTER PET");
                oled_draw_bitmap(56, 16, bmp_bird_1, 16, 16);

                // Render Footer Selector
                oled_draw_string(8, 52, "FEED");
                oled_draw_string(48, 52, "PLAY");
                oled_draw_string(84, 52, "CLEAN");

                if (menu_selection == 0) oled_draw_rect(4, 50, 32, 12, true);
                if (menu_selection == 1) oled_draw_rect(44, 50, 32, 12, true);
                if (menu_selection == 2) oled_draw_rect(80, 50, 38, 12, true);
                break;

            case STATE_GAME_FEED:
                run_feed_game(b1, b2, b3);
                break;

            case STATE_GAME_PLAY:
                run_play_game(b1, b2, b3);
                break;

            case STATE_HYDRATE_CLEAN:
                run_hydrate_clean(b1, b2, b3);
                break;
        }

        oled_send_buffer();
        sleep_ms(30);
    }
}