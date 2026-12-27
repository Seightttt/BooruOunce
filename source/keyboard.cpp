// keyboard.cpp - the on-screen QWERTY overlay.

#include "keyboard.hpp"

#include <cstring>
#include <cstdio>

#include "app.hpp"
#include "platform.hpp"

#define KB_PANEL_Y 206
#define KB_PANEL_H (SCREEN_H - KB_PANEL_Y - 14) // ends just above the bottom bar

#define KB_PITCH 121
#define KB_KEYW  113
#define KB_GAP   8
#define KB_ROWH  90
#define KB_KEYH  82
#define KB_Y0    252

static const char* ROW_LABELS[4] = {
    "1234567890",
    "qwertyuiop",
    "asdfghjkl",
    "zxcvbnm_",
};

// x of the first key in a row of n keys, centred on the screen
static int row_x0(int n)
{
    return (SCREEN_W - (n * KB_PITCH - KB_GAP)) / 2;
}

static void draw_key(int x, int y, int w, const char* label, bool accent)
{
    draw_fill_rect(x, y, w, KB_KEYH, accent ? COL_ACCENT : COL_BTN);
    draw_rect_outline(x, y, w, KB_KEYH, 2, COL_LINE);
    draw_text_center(x + w / 2, y + (KB_KEYH - 16) / 2, label,
                     accent ? COL(255, 255, 255) : COL_TEXT, 2);
}

void keyboard_draw(void)
{
    // modal scrim: the keyboard owns the screen while it is open
    draw_fill_rect(0, 0, SCREEN_W, SCREEN_H, COL(20, 22, 26));

    draw_fill_rect(8, KB_PANEL_Y, SCREEN_W - 16, KB_PANEL_H, COL_CARD);
    draw_rect_outline(8, KB_PANEL_Y, SCREEN_W - 16, KB_PANEL_H, 2, COL_LINE);

    // the tag being edited, big and centred above the keys
    char hdr[160];
    snprintf(hdr, sizeof(hdr), "%s|", current_tags);
    draw_text_center(SCREEN_W / 2, KB_PANEL_Y + 10, hdr, COL_TEXT, 2);

    for (int row = 0; row < 4; row++) {
        const char* labels = ROW_LABELS[row];
        int n = (int)strlen(labels);
        int x0 = row_x0(n);
        int y = KB_Y0 + row * KB_ROWH;
        for (int i = 0; i < n; i++) {
            char lab[2] = { labels[i], 0 };
            if (lab[0] >= 'a' && lab[0] <= 'z')
                lab[0] = (char)(lab[0] - 'a' + 'A');
            draw_key(x0 + i * KB_PITCH, y, KB_KEYW, lab, false);
        }
    }

    // bottom row: SPACE / DEL / CLR / GO
    int y = KB_Y0 + 4 * KB_ROWH;
    int space_w = 3 * KB_PITCH - KB_GAP;
    int total = space_w + 3 * (KB_KEYW + KB_GAP);
    int x = (SCREEN_W - total) / 2;
    draw_key(x, y, space_w, "SPACE", false);
    x += space_w + KB_GAP;
    draw_key(x, y, KB_KEYW, "DEL", false);
    x += KB_KEYW + KB_GAP;
    draw_key(x, y, KB_KEYW, "CLR", false);
    x += KB_KEYW + KB_GAP;
    draw_key(x, y, KB_KEYW, "GO", true);
}

int keyboard_touch(int px, int py)
{
    if (py < KB_PANEL_Y || py >= KB_PANEL_Y + KB_PANEL_H)
        return 0;

    size_t len = strlen(current_tags);

    for (int row = 0; row < 4; row++) {
        const char* labels = ROW_LABELS[row];
        int n = (int)strlen(labels);
        int x0 = row_x0(n);
        int y = KB_Y0 + row * KB_ROWH;
        if (py < y || py >= y + KB_KEYH)
            continue;
        for (int i = 0; i < n; i++) {
            int kx = x0 + i * KB_PITCH;
            if (!in_rect(px, py, kx, y, KB_KEYW, KB_KEYH))
                continue;
            if (len < sizeof(current_tags) - 1) {
                current_tags[len] = labels[i];
                current_tags[len + 1] = 0;
            }
            return 1;
        }
    }

    // bottom row
    int y = KB_Y0 + 4 * KB_ROWH;
    if (py >= y && py < y + KB_KEYH) {
        int space_w = 3 * KB_PITCH - KB_GAP;
        int total = space_w + 3 * (KB_KEYW + KB_GAP);
        int x = (SCREEN_W - total) / 2;
        if (in_rect(px, py, x, y, space_w, KB_KEYH)) {
            if (len < sizeof(current_tags) - 1) {
                current_tags[len] = ' ';
                current_tags[len + 1] = 0;
            }
            return 1;
        }
        x += space_w + KB_GAP;
        if (in_rect(px, py, x, y, KB_KEYW, KB_KEYH)) {
            if (len > 0)
                current_tags[len - 1] = 0;
            return 1;
        }
        x += KB_KEYW + KB_GAP;
        if (in_rect(px, py, x, y, KB_KEYW, KB_KEYH)) {
            current_tags[0] = 0;
            return 1;
        }
        x += KB_KEYW + KB_GAP;
        if (in_rect(px, py, x, y, KB_KEYW, KB_KEYH))
            return 2; // GO
    }

    return 0;
}