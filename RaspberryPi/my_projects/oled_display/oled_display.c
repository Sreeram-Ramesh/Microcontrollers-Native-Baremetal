#include "pico/stdlib.h"
#include "hardware/i2c.h"
#include <stdio.h>
#include <string.h>

#define I2C_PORT i2c1
#define PIN_SDA 14
#define PIN_SCL 15
#define OLED_ADDR 0x3C

#define OLED_WIDTH 128
#define OLED_HEIGHT 64
#define OLED_PAGES (OLED_HEIGHT / 8)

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

// Fully mapped font matrix using character constants for bulletproof indexing
const uint8_t font[128][5] = {
    [' '] = {0x00, 0x00, 0x00, 0x00, 0x00},
    ['/'] = {0x20, 0x10, 0x08, 0x04, 0x02}, // Explicitly defined forward slash
    ['a'] = {0x20, 0x54, 0x54, 0x54, 0x78},
    ['g'] = {0x0c, 0x52, 0x52, 0x52, 0x3e}, // Explicitly defined 'g'
    ['i'] = {0x00, 0x44, 0x7d, 0x40, 0x00},
    ['l'] = {0x00, 0x41, 0x7f, 0x40, 0x00},
    ['m'] = {0x7c, 0x04, 0x18, 0x04, 0x78},
    ['n'] = {0x7c, 0x08, 0x04, 0x04, 0x78},
    ['p'] = {0x7c, 0x14, 0x14, 0x14, 0x08},
    ['r'] = {0x7c, 0x08, 0x04, 0x04, 0x08},
    ['t'] = {0x04, 0x3f, 0x44, 0x40, 0x20},
    ['y'] = {0x0c, 0x50, 0x50, 0x50, 0x3c},
};

void oled_send_cmd(uint8_t cmd) {
    uint8_t buf[2] = {0x00, cmd};
    i2c_write_blocking(I2C_PORT, OLED_ADDR, buf, 2, false);
}

void oled_init(void) {
    oled_send_cmd(0xAE); // Turn display off
    oled_send_cmd(0xD5); // Set clock divide ratio
    oled_send_cmd(0x80); 
    oled_send_cmd(0xA8); // Set multiplex ratio
    oled_send_cmd(63);   
    oled_send_cmd(0xD3); // Set display offset
    oled_send_cmd(0x00); 
    oled_send_cmd(0x40); // Set start line to 0
    oled_send_cmd(0x8D); // Charge pump configuration
    oled_send_cmd(0x14); // Enable charge pump

    // Hardware Flip Commands
    oled_send_cmd(0xA1); // Mirror columns 
    oled_send_cmd(0xC8); // Mirror rows (Right-side up)

    oled_send_cmd(0xDA); // COM pins hardware configuration
    oled_send_cmd(0x12); 
    oled_send_cmd(0x81); // Set contrast
    oled_send_cmd(0xCF); 
    oled_send_cmd(0xA4); // Resume to RAM contents
    oled_send_cmd(0xA6); // Normal display mode
    oled_send_cmd(0xAF); // Turn display on
}

void oled_clear_buffer(void) {
    memset(frame_buffer, 0, sizeof(frame_buffer));
}

void oled_send_buffer(void) {
    uint8_t tx_buf[OLED_WIDTH + 1];
    tx_buf[0] = 0x40; // Data mode indicator

    for (uint8_t page = 0; page < OLED_PAGES; page++) {
        oled_send_cmd(0xB0 + page); 
        oled_send_cmd(0x00);        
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

    if (on) {
        frame_buffer[index] |= (1 << bit);
    } else {
        frame_buffer[index] &= ~(1 << bit);
    }
}

void oled_draw_char(int x, int y, char c, bool bold) {
    // Direct index lookup using ASCII value
    for (int col = 0; col < 5; col++) {
        uint8_t line = font[(uint8_t)c][col];
        
        for (int row = 0; row < 8; row++) {
            if (line & (1 << row)) {
                oled_draw_pixel(x + col, y + row, true);
                if (bold) {
                    // Shadow pixel to create the bold effect cleanly
                    oled_draw_pixel(x + col + 1, y + row, true);
                }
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
    oled_clear_buffer(); 

    // Render text vertically centered at pixel row Y=28
    oled_draw_string_centered(28, "r/tamilyapping", true); 

    oled_send_buffer(); 

    while (true) {
        tight_loop_contents();
    }
}
