#include "pico/stdlib.h"
#include "hardware/i2c.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define I2C_PORT i2c1
#define PIN_SDA 14
#define PIN_SCL 15
#define OLED_ADDR 0x3C

#define OLED_WIDTH 128
#define OLED_HEIGHT 64
#define OLED_PAGES (OLED_HEIGHT / 8)

#define BUTTON_1 2
#define BUTTON_2 3
#define BUTTON_3 4

// Global Frame Buffer in the RP2040's internal RAM
uint8_t frame_buffer[OLED_WIDTH * OLED_PAGES];

// Forward declarations
void oled_send_cmd(uint8_t cmd);
void oled_init(void);
void oled_clear_buffer(void);
void oled_send_buffer(void);
void oled_draw_pixel(int x, int y, bool on);
void oled_draw_char(int x, int y, char c, bool bold);
void oled_draw_string_centered(int y, const char *str, bool bold);
void draw_tamagotchi_status_bar(uint8_t active_icon);
void render_minimal_status_bar(uint8_t active_state);

// Lightweight, crisp font for text labels
const uint8_t font[128][5] = {
    [' '] = {0x00, 0x00, 0x00, 0x00, 0x00},
    ['!'] = {0x00, 0x00, 0x5f, 0x00, 0x00},
    [':'] = {0x00, 0x36, 0x36, 0x00, 0x00},
    ['A'] = {0x7c, 0x12, 0x12, 0x12, 0x7c},
    ['C'] = {0x3e, 0x41, 0x41, 0x41, 0x22},
    ['D'] = {0x7f, 0x41, 0x41, 0x22, 0x1c},
    ['E'] = {0x7f, 0x49, 0x49, 0x49, 0x41},
    ['F'] = {0x7f, 0x09, 0x09, 0x09, 0x01},
    ['L'] = {0x7f, 0x40, 0x40, 0x40, 0x40},
    ['N'] = {0x7f, 0x04, 0x08, 0x10, 0x7f},
    ['P'] = {0x7f, 0x09, 0x09, 0x09, 0x06},
    ['R'] = {0x7f, 0x09, 0x19, 0x29, 0x46},
    ['T'] = {0x01, 0x01, 0x7f, 0x01, 0x01},
    ['U'] = {0x3f, 0x40, 0x40, 0x40, 0x3f},
    ['Y'] = {0x07, 0x08, 0x70, 0x08, 0x07},
};

// ----------------------------------------------------------------------------
// GRAPHICS PRIMITIVES (Line & Shape Engines)
// ----------------------------------------------------------------------------

void oled_draw_pixel(int x, int y, bool on) {
    if (x < 0 || x >= OLED_WIDTH || y < 0 || y >= OLED_HEIGHT) return;
    int page = y / 8;
    int bit = y % 8;
    int index = (page * OLED_WIDTH) + x;
    if (on) frame_buffer[index] |= (1 << bit);
    else frame_buffer[index] &= ~(1 << bit);
}

// Bresenham's Line Algorithm for drawing perfectly sharp lines
void oled_draw_line(int x0, int y0, int x1, int y1, bool on) {
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy, e2;

    while (true) {
        oled_draw_pixel(x0, y0, on);
        if (x0 == x1 && y0 == y1) break;
        e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

// Draws an unfilled geometric box
void oled_draw_rect(int x, int y, int w, int h, bool on) {
    for (int i = 0; i < w; i++) {
        oled_draw_pixel(x + i, y, on);         // Top edge
        oled_draw_pixel(x + i, y + h - 1, on); // Bottom edge
    }
    for (int i = 0; i < h; i++) {
        oled_draw_pixel(x, y + i, on);         // Left edge
        oled_draw_pixel(x + w - 1, y + i, on); // Right edge
    }
}

// ----------------------------------------------------------------------------
// MINIMALIST CHARACTER GRAPHICS
// ----------------------------------------------------------------------------

void draw_minimal_egg(int cx, int cy) {
    // Sharp diamond/rounded minimalist contour lines
    oled_draw_line(cx, cy - 12, cx - 8, cy, true);
    oled_draw_line(cx - 8, cy, cx, cy + 12, true);
    oled_draw_line(cx, cy + 12, cx + 8, cy, true);
    oled_draw_line(cx + 8, cy, cx, cy - 12, true);
    
    // Minimal face details inside the egg
    oled_draw_pixel(cx - 3, cy - 2, true); // Left Eye
    oled_draw_pixel(cx + 3, cy - 2, true); // Right Eye
    oled_draw_line(cx - 2, cy + 3, cx + 2, cy + 3, true); // Mouth
}

void draw_minimal_bird(int cx, int cy, bool wings_up) {
    // Crisp square body box representing the pet frame
    oled_draw_rect(cx - 8, cy - 8, 16, 16, true);
    
    // Eyes & Beak
    oled_draw_pixel(cx - 3, cy - 3, true); 
    oled_draw_pixel(cx + 3, cy - 3, true);
    oled_draw_pixel(cx, cy, true); 

    // Straight, high-legibility wing vectors
    if (wings_up) {
        oled_draw_line(cx - 8, cy, cx - 14, cy - 5, true); // Left wing up
        oled_draw_line(cx + 7, cy, cx + 13, cy - 5, true); // Right wing up
    } else {
        oled_draw_line(cx - 8, cy, cx - 14, cy + 5, true); // Left wing down
        oled_draw_line(cx + 7, cy, cx + 13, cy + 5, true); // Right wing down
    }
}

void draw_minimal_sick(int cx, int cy) {
    // Standard body outline shifted slightly left
    oled_draw_rect(cx - 14, cy - 8, 16, 16, true);
    oled_draw_pixel(cx - 9, cy - 3, true); 
    oled_draw_pixel(cx - 3, cy - 3, true);
    oled_draw_line(cx - 8, cy + 2, cx - 4, cy + 2, true); // Flat sad mouth

    // High contrast Attention marker ("!") directly to the right
    int ax = cx + 10;
    oled_draw_line(ax, cy - 8, ax, cy + 1, true); // Exclamation stem
    oled_draw_pixel(ax, cy + 5, true);            // Exclamation dot
}

// ----------------------------------------------------------------------------
// INTERFACE SELECTION FOOTER
// ----------------------------------------------------------------------------

void render_minimal_status_bar(uint8_t active_state) {
    // Clean horizontal framing separator divider
    for (int x = 0; x < OLED_WIDTH; x++) {
        oled_draw_pixel(x, 48, true);
    }

    // Print text options cleanly
    // Format coordinates: X, Y, string, bold
    oled_draw_char(10, 52, 'F', false); oled_draw_char(16, 52, 'E', false); 
    oled_draw_char(22, 52, 'E', false); oled_draw_char(28, 52, 'D', false); // "FEED" at X=10

    oled_draw_char(52, 52, 'P', false); oled_draw_char(58, 52, 'L', false); 
    oled_draw_char(64, 52, 'A', false); oled_draw_char(70, 52, 'Y', false); // "PLAY" at X=52

    oled_draw_char(90, 52, 'C', false); oled_draw_char(96, 52, 'L', false); 
    oled_draw_char(102, 52, 'E', false); oled_draw_char(108, 52, 'A', false); oled_draw_char(114, 52, 'N', false); // "CLEAN" at X=90

    // Highlight active selection block with a clean boundary rectangle
    if (active_state == 1) oled_draw_rect(6, 50, 30, 12, true);
    if (active_state == 2) oled_draw_rect(48, 50, 30, 12, true);
    if (active_state == 3) oled_draw_rect(86, 50, 38, 12, true);
}

// ----------------------------------------------------------------------------
// STANDARD DRIVER & HARDWARE INTERFACES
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
        oled_send_cmd(0x02); // SH1106 column adjustment mapping
        oled_send_cmd(0x10);        
        memcpy(&tx_buf[1], &frame_buffer[page * OLED_WIDTH], OLED_WIDTH);
        i2c_write_blocking(I2C_PORT, OLED_ADDR, tx_buf, OLED_WIDTH + 1, false);
    }
}

void oled_draw_char(int x, int y, char c, bool bold) {
    for (int col = 0; col < 5; col++) {
        uint8_t line = font[(uint8_t)c][col];
        for (int row = 0; row < 8; row++) {
            if (line & (1 << row)) {
                oled_draw_pixel(x + col, y + row, true);
                if (bold) oled_draw_pixel(x + col + 1, y + row, true);
            }
        }
    }
}

void oled_draw_string_centered(int y, const char *str, bool bold) {
    int len = strlen(str);
    int char_width = bold ? 6 : 5; 
    int spacing = 1;
    int total_width = (len * char_width) + ((len - 1) * spacing);
    int start_x = (OLED_WIDTH - total_width) / 2;
    for (int i = 0; i < len; i++) {
        oled_draw_char(start_x, y, str[i], bold);
        start_x += char_width + spacing;
    }
}

int main() {
    stdio_init_all();

    i2c_init(I2C_PORT, 400 * 1000);
    gpio_set_function(PIN_SDA, GPIO_FUNC_I2C);
    gpio_set_function(PIN_SCL, GPIO_FUNC_I2C);
    gpio_pull_up(PIN_SDA);
    gpio_pull_up(PIN_SCL);

    oled_init(); 

    uint8_t buttons[] = {BUTTON_1, BUTTON_2, BUTTON_3};
    for(int i = 0; i < 3; i++) {
        gpio_init(buttons[i]);
        gpio_set_dir(buttons[i], GPIO_IN);
        gpio_pull_down(buttons[i]);
    }

    uint8_t current_state = 1;
    bool toggle_animation = false;
    uint32_t loop_counter = 0;

    while (true) {
        loop_counter++;
        if (loop_counter % 15 == 0) {
            toggle_animation = !toggle_animation; // Slow down wing flapping toggle rate
        }

        // Capture button input states
        if (gpio_get(BUTTON_1)) { current_state = 1; }
        else if (gpio_get(BUTTON_2)) { current_state = 2; }
        else if (gpio_get(BUTTON_3)) { current_state = 3; }

        oled_clear_buffer();

        // 1. Unified Global Header Style
        oled_draw_string_centered(2, "FLUTTER PET", true);

        // 2. Clear Geometric Character Engine
        if (current_state == 1) {
            draw_minimal_egg(64, 30); // Center at X=64, Y=30
        } 
        else if (current_state == 2) {
            draw_minimal_bird(64, 30, toggle_animation); // Flaps wings dynamically
        } 
        else if (current_state == 3) {
            draw_minimal_sick(64, 30); // Shows pet + crisp clear "!" warning sign
        }

        // 3. Clear Textual Menu Footer Layout
        render_minimal_status_bar(current_state);

        oled_send_buffer();
        sleep_ms(20);
    }
}
