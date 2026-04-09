#include "efi.h"
#include "bootproto.h"
#include "telnet.h"
#include "font8x8.h"

// ============================================================
// Constants and Color Palette
// ============================================================
#define SCREEN_W 800
#define SCREEN_H 600
#define TASKBAR_H 28
#define DESKTOP_H (SCREEN_H - TASKBAR_H)
#define TITLE_H 20
#define BORDER 3
#define BTN_W 16
#define BTN_H 14
#define MAX_WINDOWS 8
#define FONT_W 8
#define FONT_H 8

// Win 3.1 colors
#define COL_DESKTOP     0x00008080
#define COL_WINDOW      0x00C0C0C0
#define COL_TITLE_ACT   0x00000080
#define COL_TITLE_INACT 0x00808080
#define COL_WHITE       0x00FFFFFF
#define COL_LTGRAY      0x00C0C0C0
#define COL_DKGRAY      0x00808080
#define COL_BLACK       0x00000000
#define COL_RED         0x00FF0000
#define COL_TASKBAR     0x00C0C0C0
#define COL_TRANSPARENT 0xFF000000

// ============================================================
// String/memory helpers (freestanding — no libc)
// ============================================================
static int my_strlen(const char *s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}

static int my_strcmp(const char *a, const char *b) {
    while (*a && *b && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

static bool my_starts(const char *s, const char *prefix) {
    while (*prefix) {
        if (*s != *prefix) return false;
        s++; prefix++;
    }
    return true;
}

static void my_strcpy(char *dst, const char *src) {
    while ((*dst++ = *src++));
}

static void my_memset(void *dst, int val, int n) {
    unsigned char *d = (unsigned char *)dst;
    for (int i = 0; i < n; i++) d[i] = (unsigned char)val;
}

static void my_memcpy(void *dst, const void *src, int n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    for (int i = 0; i < n; i++) d[i] = s[i];
}

static void my_memmove(void *dst, const void *src, int n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    if (d < s) {
        for (int i = 0; i < n; i++) d[i] = s[i];
    } else {
        for (int i = n - 1; i >= 0; i--) d[i] = s[i];
    }
}

static __attribute__((unused)) int my_wstrlen(const CHAR16 *s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}

// ============================================================
// Window types and structs
// ============================================================
typedef enum { WIN_NONE = 0, WIN_PROGMAN, WIN_TERMINAL, WIN_FILEMGR, WIN_CLOCK, WIN_ABOUT, WIN_BOOTMGR, WIN_EFIVARS, WIN_CPUINFO, WIN_MEMMAP, WIN_DISKINFO, WIN_BOOTLINUX, WIN_EDITOR, WIN_USBINFO, WIN_NETINFO, WIN_SECBOOT } WinType;

typedef struct {
    bool active, minimized;
    WinType type;
    int x, y, w, h;
    int z;
    char title[40];
    // Terminal state
    char text[80 * 25];
    int text_len;
    int cursor_col, cursor_row;
    char cmd[128];
    int cmd_len;
    // File manager state
    char files[32][40];
    int file_count;
    // Boot manager / EFI vars state
    int scroll_top;         // scroll offset for lists
    int selected;           // selected item index
    int item_count;         // total items loaded
} Window;

// Boot entry storage (shared across boot manager windows)
#define MAX_BOOT_ENTRIES 16
static struct {
    uint16_t id;            // e.g. 0x0001 for Boot0001
    char     desc[80];      // description string
    bool     active;
} BootEntries[MAX_BOOT_ENTRIES];
static int BootEntryCount = 0;
static uint16_t BootOrder[MAX_BOOT_ENTRIES];
static int BootOrderCount = 0;

// EFI variable storage (shared across efivar windows)
#define MAX_EFIVARS 128
static struct {
    CHAR16   name[64];
    EFI_GUID guid;
    uint32_t attrs;
    UINTN    size;
} EfiVars[MAX_EFIVARS];
static int EfiVarCount = 0;

// ============================================================
// Globals
// ============================================================
static EFI_SYSTEM_TABLE        *ST;
static EFI_BOOT_SERVICES       *BS;
static EFI_HANDLE               SelfImage;
static EFI_FILE_PROTOCOL       *RootDir;
static EFI_FILE_PROTOCOL       *UsbRootDir;    // original USB volume root
static EFI_FILE_PROTOCOL       *RamdiskRootDir; // ramdisk volume root
static char                     CurrentPath[128] = "USB:\\";
static EFI_GRAPHICS_OUTPUT_PROTOCOL *GOP;
static uint32_t                *Framebuffer;
static uint32_t                 Pitch;

// Mouse state
static int  MouseX = 400, MouseY = 300;
static int  OldMouseX, OldMouseY;
static bool MouseReady = false;
static bool CursorSaved = false;
static uint8_t PrevButton = 0;
static uint32_t CursorBackup[16 * 16];

// Window manager
static Window windows[MAX_WINDOWS];
static Window *focused = NULL;
static Window *drag_win = NULL;
static int drag_off_x, drag_off_y;
static bool need_redraw = true;
static int next_z = 1;

// Keyboard navigation
static int pm_selected = 0;  // selected icon index in Program Manager
#define PM_ICON_COUNT 14

// Double buffer
static uint32_t BackBuf[SCREEN_W * SCREEN_H];

// Arrow cursor bitmap (16x16)
static const uint16_t CursorBitmap[16] = {
    0x8000, 0xC000, 0xE000, 0xF000,
    0xF800, 0xFC00, 0xFE00, 0xFF00,
    0xF800, 0xD800, 0x8C00, 0x0C00,
    0x0600, 0x0600, 0x0000, 0x0000,
};

// ============================================================
// Helpers
// ============================================================
static void print(CHAR16 *s) {
    ST->ConOut->OutputString(ST->ConOut, s);
}

static void stall(UINTN us) {
    BS->Stall(us);
}

// ============================================================
// Framebuffer drawing
// ============================================================
static inline void put_pixel(int x, int y, uint32_t color) {
    if (x >= 0 && x < SCREEN_W && y >= 0 && y < SCREEN_H)
        BackBuf[y * SCREEN_W + x] = color;
}

static inline uint32_t get_pixel(int x, int y) {
    if (x >= 0 && x < SCREEN_W && y >= 0 && y < SCREEN_H)
        return BackBuf[y * SCREEN_W + x];
    return 0;
}

static void flip(void) {
    // Copy back buffer to framebuffer, row by row (Pitch may differ from SCREEN_W)
    for (int y = 0; y < SCREEN_H; y++)
        my_memcpy(&Framebuffer[y * Pitch], &BackBuf[y * SCREEN_W], SCREEN_W * 4);
}

static void fill_rect(int x, int y, int w, int h, uint32_t color) {
    for (int row = y; row < y + h; row++)
        for (int col = x; col < x + w; col++)
            put_pixel(col, row, color);
}

static void hline(int x, int y, int w, uint32_t color) {
    for (int i = 0; i < w; i++) put_pixel(x + i, y, color);
}

static void vline(int x, int y, int h, uint32_t color) {
    for (int i = 0; i < h; i++) put_pixel(x, y + i, color);
}

// ============================================================
// Font Engine
// ============================================================
static void draw_char(int x, int y, char ch, uint32_t fg, uint32_t bg) {
    unsigned char c = (unsigned char)ch;
    if (c > 127) c = '?';
    const uint8_t *glyph = font8x8[c];
    for (int row = 0; row < FONT_H; row++) {
        uint8_t bits = glyph[row];
        for (int col = 0; col < FONT_W; col++) {
            if (bits & (1 << col)) {
                put_pixel(x + col, y + row, fg);
            } else if (bg != COL_TRANSPARENT) {
                put_pixel(x + col, y + row, bg);
            }
        }
    }
}

static void draw_text(int x, int y, const char *str, uint32_t fg, uint32_t bg) {
    while (*str) {
        draw_char(x, y, *str, fg, bg);
        x += FONT_W;
        str++;
    }
}

static __attribute__((unused)) void draw_text16(int x, int y, const CHAR16 *str, uint32_t fg, uint32_t bg) {
    while (*str) {
        char c = (char)(*str & 0x7F);
        draw_char(x, y, c, fg, bg);
        x += FONT_W;
        str++;
    }
}

// ============================================================
// 3D Bevel Primitives
// ============================================================
static void draw_raised(int x, int y, int w, int h) {
    fill_rect(x, y, w, h, COL_WINDOW);
    // White on top and left (inside)
    hline(x, y, w, COL_WHITE);
    vline(x, y, h, COL_WHITE);
    // Dark gray on bottom and right (inside)
    hline(x, y + h - 2, w, COL_DKGRAY);
    vline(x + w - 2, y, h, COL_DKGRAY);
    // Black outside dark gray
    hline(x, y + h - 1, w, COL_BLACK);
    vline(x + w - 1, y, h, COL_BLACK);
}

static void draw_sunken(int x, int y, int w, int h) {
    fill_rect(x, y, w, h, COL_WINDOW);
    // Dark on top and left
    hline(x, y, w, COL_DKGRAY);
    vline(x, y, h, COL_DKGRAY);
    // Black inner edge
    hline(x + 1, y + 1, w - 2, COL_BLACK);
    vline(x + 1, y + 1, h - 2, COL_BLACK);
    // White on bottom and right
    hline(x, y + h - 1, w, COL_WHITE);
    vline(x + w - 1, y, h, COL_WHITE);
}

// ============================================================
// Desktop and Taskbar
// ============================================================
static void draw_desktop(void) {
    fill_rect(0, 0, SCREEN_W, DESKTOP_H, COL_DESKTOP);
}

static void get_time(int *hh, int *mm, int *ss) {
    EFI_TIME t;
    ST->RuntimeServices->GetTime(&t, NULL);
    *hh = t.Hour;
    *mm = t.Minute;
    *ss = t.Second;
}

static void draw_taskbar(void) {
    // Raised taskbar
    draw_raised(0, DESKTOP_H, SCREEN_W, TASKBAR_H);

    // Start button
    draw_raised(2, DESKTOP_H + 2, 56, TASKBAR_H - 4);
    draw_text(8, DESKTOP_H + 8, "Start", COL_BLACK, COL_WINDOW);

    // Clock on right
    {
        int hh, mm, ss;
        get_time(&hh, &mm, &ss);
        char buf[6];
        buf[0] = '0' + hh / 10;
        buf[1] = '0' + hh % 10;
        buf[2] = ':';
        buf[3] = '0' + mm / 10;
        buf[4] = '0' + mm % 10;
        buf[5] = 0;
        draw_sunken(SCREEN_W - 56, DESKTOP_H + 2, 54, TASKBAR_H - 4);
        draw_text(SCREEN_W - 48, DESKTOP_H + 8, buf, COL_BLACK, COL_WINDOW);
    }

    // Taskbar buttons for active windows
    int bx = 62;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (windows[i].active) {
            int bw = 100;
            if (bx + bw > SCREEN_W - 60) break;
            if (&windows[i] == focused)
                draw_sunken(bx, DESKTOP_H + 2, bw, TASKBAR_H - 4);
            else
                draw_raised(bx, DESKTOP_H + 2, bw, TASKBAR_H - 4);
            // Truncate title to fit
            char tbuf[14];
            int tlen = my_strlen(windows[i].title);
            if (tlen > 12) tlen = 12;
            my_memcpy(tbuf, windows[i].title, tlen);
            tbuf[tlen] = 0;
            draw_text(bx + 4, DESKTOP_H + 8, tbuf, COL_BLACK, COL_WINDOW);
            bx += bw + 2;
        }
    }
}

// ============================================================
// Window Content Renderers
// ============================================================
static void draw_progman_content(Window *w);
static void draw_terminal_content(Window *w);
static void draw_filemgr_content(Window *w);
static void draw_clock_content(Window *w);
static void draw_about_content(Window *w);
static void draw_bootmgr_content(Window *w);
static void draw_efivars_content(Window *w);

// ---- Boot Manager data loading ----
static void load_boot_entries(void) {
    EFI_GUID glob = EFI_GLOBAL_VARIABLE_GUID;
    // Read BootOrder
    UINTN bo_size = sizeof(BootOrder);
    EFI_STATUS st = ST->RuntimeServices->GetVariable(
        u"BootOrder", &glob, NULL, &bo_size, BootOrder);
    if (st == EFI_SUCCESS) {
        BootOrderCount = (int)(bo_size / sizeof(uint16_t));
    } else {
        BootOrderCount = 0;
    }
    // Read each BootXXXX entry
    BootEntryCount = 0;
    for (int i = 0; i < BootOrderCount && BootEntryCount < MAX_BOOT_ENTRIES; i++) {
        CHAR16 varname[16];
        // Build "BootXXXX" name
        varname[0] = 'B'; varname[1] = 'o'; varname[2] = 'o'; varname[3] = 't';
        uint16_t id = BootOrder[i];
        varname[4] = "0123456789ABCDEF"[(id >> 12) & 0xF];
        varname[5] = "0123456789ABCDEF"[(id >> 8) & 0xF];
        varname[6] = "0123456789ABCDEF"[(id >> 4) & 0xF];
        varname[7] = "0123456789ABCDEF"[id & 0xF];
        varname[8] = 0;

        uint8_t data[512];
        UINTN data_size = sizeof(data);
        st = ST->RuntimeServices->GetVariable(varname, &glob, NULL, &data_size, data);
        if (st != EFI_SUCCESS) continue;

        // EFI_LOAD_OPTION: uint32_t Attributes, uint16_t FilePathListLength,
        // then CHAR16 Description[], then device path, then optional data
        BootEntries[BootEntryCount].id = id;
        CHAR16 *desc = (CHAR16 *)(data + 6); // offset past attrs(4) + fplen(2)
        int j = 0;
        while (desc[j] && j < 79) {
            BootEntries[BootEntryCount].desc[j] = (char)(desc[j] & 0x7F);
            j++;
        }
        BootEntries[BootEntryCount].desc[j] = 0;
        uint32_t attrs = *(uint32_t *)data;
        BootEntries[BootEntryCount].active = (attrs & 1) != 0; // LOAD_OPTION_ACTIVE
        BootEntryCount++;
    }
}

static void boot_move_entry(int from, int to) {
    if (from < 0 || from >= BootOrderCount || to < 0 || to >= BootOrderCount) return;
    uint16_t tmp = BootOrder[from];
    if (from < to) {
        for (int i = from; i < to; i++) BootOrder[i] = BootOrder[i + 1];
    } else {
        for (int i = from; i > to; i--) BootOrder[i] = BootOrder[i - 1];
    }
    BootOrder[to] = tmp;
    // Write back to NVRAM
    EFI_GUID glob = EFI_GLOBAL_VARIABLE_GUID;
    ST->RuntimeServices->SetVariable(
        u"BootOrder", &glob,
        EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
        BootOrderCount * sizeof(uint16_t), BootOrder);
    // Reload
    load_boot_entries();
}

// ---- EFI Variable enumeration ----
static void load_efivars(void) {
    EfiVarCount = 0;
    CHAR16 name[256];
    EFI_GUID guid;
    name[0] = 0;
    my_memset(&guid, 0, sizeof(guid));

    while (EfiVarCount < MAX_EFIVARS) {
        UINTN name_size = sizeof(name);
        EFI_STATUS st = ST->RuntimeServices->GetNextVariableName(&name_size, name, &guid);
        if (st != EFI_SUCCESS) break;

        // Copy name
        int j = 0;
        while (name[j] && j < 63) {
            EfiVars[EfiVarCount].name[j] = name[j];
            j++;
        }
        EfiVars[EfiVarCount].name[j] = 0;
        my_memcpy(&EfiVars[EfiVarCount].guid, &guid, sizeof(guid));

        // Get size and attributes
        UINTN data_size = 0;
        uint32_t attrs = 0;
        ST->RuntimeServices->GetVariable(name, &guid, &attrs, &data_size, NULL);
        EfiVars[EfiVarCount].attrs = attrs;
        EfiVars[EfiVarCount].size = data_size;
        EfiVarCount++;
    }
}

static void draw_progman_content(Window *w) {
    int cx = w->x + BORDER + 8;
    int cy = w->y + TITLE_H + BORDER + 8;
    int icon_spacing_x = 80;
    int icon_spacing_y = 70;

    // Icon data: name, row, col
    const char *names[] = {"Terminal", "Files", "Clock", "About", "Boot Mgr", "EFI Vars", "CPU Info", "Mem Map", "Disks", "Boot Linux", "Editor", "USB", "Network", "SecureBoot"};

    for (int i = 0; i < PM_ICON_COUNT; i++) {
        int ix = cx + (i % 3) * icon_spacing_x;
        int iy = cy + (i / 3) * icon_spacing_y;

        // Selection highlight
        if (w == focused && i == pm_selected) {
            fill_rect(ix - 2, iy - 2, 52, 64, COL_TITLE_ACT);
        }

        // Draw icon background (48x48)
        fill_rect(ix, iy, 48, 48, COL_WHITE);
        // Border around icon
        hline(ix, iy, 48, COL_BLACK);
        hline(ix, iy + 47, 48, COL_BLACK);
        vline(ix, iy, 48, COL_BLACK);
        vline(ix + 47, iy, 48, COL_BLACK);

        // Draw icon-specific content
        switch (i) {
            case 0: // Terminal: black rect with ">_"
                fill_rect(ix + 6, iy + 6, 36, 36, COL_BLACK);
                draw_text(ix + 10, iy + 20, ">_", 0x0000FF00, COL_TRANSPARENT);
                break;
            case 1: // Files: yellow folder shape
                fill_rect(ix + 6, iy + 14, 36, 28, 0x00FFFF00);
                fill_rect(ix + 6, iy + 10, 16, 4, 0x00FFFF00);
                hline(ix + 6, iy + 14, 36, COL_BLACK);
                hline(ix + 6, iy + 10, 16, COL_BLACK);
                vline(ix + 6, iy + 10, 32, COL_BLACK);
                vline(ix + 41, iy + 14, 28, COL_BLACK);
                hline(ix + 6, iy + 41, 36, COL_BLACK);
                vline(ix + 21, iy + 10, 4, COL_BLACK);
                break;
            case 2: // Clock: circle with hands
                for (int a = 0; a < 360; a++) {
                    // Approximate circle with filled pixels
                    // Simple approach: draw boundary
                }
                // Simple square clock face
                fill_rect(ix + 8, iy + 8, 32, 32, COL_WHITE);
                hline(ix + 8, iy + 8, 32, COL_BLACK);
                hline(ix + 8, iy + 39, 32, COL_BLACK);
                vline(ix + 8, iy + 8, 32, COL_BLACK);
                vline(ix + 39, iy + 8, 32, COL_BLACK);
                // Hands: hour (short) and minute (long)
                vline(ix + 24, iy + 14, 10, COL_BLACK); // minute hand up
                hline(ix + 24, iy + 24, 8, COL_BLACK);  // hour hand right
                break;
            case 3: // About: blue "i"
                fill_rect(ix + 6, iy + 6, 36, 36, 0x000000FF);
                draw_char(ix + 20, iy + 18, 'i', COL_WHITE, COL_TRANSPARENT);
                break;
            case 4: // Boot Mgr: disk icon
                fill_rect(ix + 6, iy + 6, 36, 36, COL_LTGRAY);
                hline(ix + 6, iy + 6, 36, COL_BLACK);
                hline(ix + 6, iy + 41, 36, COL_BLACK);
                vline(ix + 6, iy + 6, 36, COL_BLACK);
                vline(ix + 41, iy + 6, 36, COL_BLACK);
                draw_text(ix + 10, iy + 14, "BOOT", COL_BLACK, COL_TRANSPARENT);
                draw_text(ix + 10, iy + 24, "1234", COL_DKGRAY, COL_TRANSPARENT);
                break;
            case 5: // EFI Vars
                fill_rect(ix + 6, iy + 6, 36, 36, 0x00008000);
                draw_text(ix + 10, iy + 12, "EFI", COL_WHITE, COL_TRANSPARENT);
                draw_text(ix + 10, iy + 24, "VAR", COL_WHITE, COL_TRANSPARENT);
                break;
            case 6: // CPU Info
                fill_rect(ix + 6, iy + 6, 36, 36, 0x00804000);
                draw_text(ix + 10, iy + 12, "CPU", COL_WHITE, COL_TRANSPARENT);
                draw_text(ix + 12, iy + 24, "id", COL_WHITE, COL_TRANSPARENT);
                break;
            case 7: // Mem Map
                fill_rect(ix + 6, iy + 6, 36, 36, 0x00800080);
                draw_text(ix + 10, iy + 12, "MEM", COL_WHITE, COL_TRANSPARENT);
                draw_text(ix + 10, iy + 24, "MAP", COL_WHITE, COL_TRANSPARENT);
                break;
            case 8: // Disks
                fill_rect(ix + 6, iy + 6, 36, 36, COL_DKGRAY);
                draw_text(ix + 8, iy + 12, "DISK", COL_WHITE, COL_TRANSPARENT);
                draw_text(ix + 10, iy + 24, "I/O", COL_WHITE, COL_TRANSPARENT);
                break;
            case 11: // USB
                fill_rect(ix + 6, iy + 6, 36, 36, 0x00404040);
                draw_text(ix + 10, iy + 12, "USB", COL_WHITE, COL_TRANSPARENT);
                draw_text(ix + 12, iy + 24, "<>", 0x0000CCFF, COL_TRANSPARENT);
                hline(ix + 6, iy + 6, 36, COL_BLACK);
                hline(ix + 6, iy + 41, 36, COL_BLACK);
                vline(ix + 6, iy + 6, 36, COL_BLACK);
                vline(ix + 41, iy + 6, 36, COL_BLACK);
                break;
            case 10: // Editor
                fill_rect(ix + 6, iy + 6, 36, 36, COL_WHITE);
                hline(ix + 6, iy + 6, 36, COL_BLACK);
                hline(ix + 6, iy + 41, 36, COL_BLACK);
                vline(ix + 6, iy + 6, 36, COL_BLACK);
                vline(ix + 41, iy + 6, 36, COL_BLACK);
                draw_text(ix + 10, iy + 10, "abc", COL_BLACK, COL_TRANSPARENT);
                draw_text(ix + 10, iy + 20, "def", COL_DKGRAY, COL_TRANSPARENT);
                draw_text(ix + 10, iy + 30, "___", COL_BLACK, COL_TRANSPARENT);
                break;
            case 9: // Boot Linux
                fill_rect(ix + 6, iy + 6, 36, 36, 0x00000000);
                draw_text(ix + 8, iy + 10, "TUX", 0x00FFCC00, COL_TRANSPARENT);
                draw_text(ix + 8, iy + 22, ">_", 0x0000FF00, COL_TRANSPARENT);
                hline(ix + 6, iy + 6, 36, 0x00FFCC00);
                hline(ix + 6, iy + 41, 36, 0x00FFCC00);
                vline(ix + 6, iy + 6, 36, 0x00FFCC00);
                vline(ix + 41, iy + 6, 36, 0x00FFCC00);
                break;
            case 12: // Network
                fill_rect(ix + 6, iy + 6, 36, 36, 0x00004080);
                draw_text(ix + 10, iy + 12, "NET", COL_WHITE, COL_TRANSPARENT);
                draw_text(ix + 10, iy + 24, "<->", 0x0000FFFF, COL_TRANSPARENT);
                hline(ix + 6, iy + 6, 36, COL_BLACK);
                hline(ix + 6, iy + 41, 36, COL_BLACK);
                vline(ix + 6, iy + 6, 36, COL_BLACK);
                vline(ix + 41, iy + 6, 36, COL_BLACK);
                break;
            case 13: // Secure Boot
                fill_rect(ix + 6, iy + 6, 36, 36, 0x00800000);
                draw_text(ix + 8, iy + 10, "SEC", COL_WHITE, COL_TRANSPARENT);
                draw_text(ix + 8, iy + 22, "KEY", 0x00FFFF00, COL_TRANSPARENT);
                hline(ix + 6, iy + 6, 36, COL_BLACK);
                hline(ix + 6, iy + 41, 36, COL_BLACK);
                vline(ix + 6, iy + 6, 36, COL_BLACK);
                vline(ix + 41, iy + 6, 36, COL_BLACK);
                break;
        }

        // Label below icon
        int nlen = my_strlen(names[i]);
        int lx = ix + (48 - nlen * FONT_W) / 2;
        uint32_t label_fg = (w == focused && i == pm_selected) ? COL_WHITE : COL_WHITE;
        uint32_t label_bg = (w == focused && i == pm_selected) ? COL_TITLE_ACT : COL_TRANSPARENT;
        draw_text(lx, iy + 50, names[i], label_fg, label_bg);
    }
}

static void draw_terminal_content(Window *w) {
    int cx = w->x + BORDER;
    int cy = w->y + TITLE_H + BORDER;
    int cw = w->w - BORDER * 2;
    int ch = w->h - TITLE_H - BORDER * 2;

    // Sunken area with black background
    draw_sunken(cx, cy, cw, ch);
    fill_rect(cx + 2, cy + 2, cw - 4, ch - 4, COL_BLACK);

    // Render text buffer
    int max_cols = (cw - 8) / FONT_W;
    int max_rows = (ch - 8) / FONT_H;
    if (max_cols > 80) max_cols = 80;
    if (max_rows > 25) max_rows = 25;

    for (int row = 0; row < max_rows; row++) {
        for (int col = 0; col < max_cols; col++) {
            char c = w->text[row * 80 + col];
            if (c >= 32 && c < 127) {
                draw_char(cx + 4 + col * FONT_W, cy + 4 + row * FONT_H, c, 0x0000FF00, COL_TRANSPARENT);
            }
        }
    }

    // Draw cursor (blinking block)
    if (w == focused) {
        int cur_x = cx + 4 + w->cursor_col * FONT_W;
        int cur_y = cy + 4 + w->cursor_row * FONT_H;
        fill_rect(cur_x, cur_y, FONT_W, FONT_H, 0x0000FF00);
    }
}

static void draw_filemgr_content(Window *w) {
    int cx = w->x + BORDER;
    int cy = w->y + TITLE_H + BORDER;
    int cw = w->w - BORDER * 2;
    int ch = w->h - TITLE_H - BORDER * 2;

    draw_sunken(cx, cy, cw, ch);
    fill_rect(cx + 2, cy + 2, cw - 4, ch - 4, COL_WHITE);

    for (int i = 0; i < w->file_count && i < 20; i++) {
        draw_text(cx + 6, cy + 4 + i * (FONT_H + 2), w->files[i], COL_BLACK, COL_TRANSPARENT);
    }
}

static void draw_clock_content(Window *w) {
    int cx = w->x + BORDER + 10;
    int cy = w->y + TITLE_H + BORDER + 20;

    int hh, mm, ss;
    get_time(&hh, &mm, &ss);

    // Large time: draw each digit 2x size
    char buf[9];
    buf[0] = '0' + hh / 10;
    buf[1] = '0' + hh % 10;
    buf[2] = ':';
    buf[3] = '0' + mm / 10;
    buf[4] = '0' + mm % 10;
    buf[5] = ':';
    buf[6] = '0' + ss / 10;
    buf[7] = '0' + ss % 10;
    buf[8] = 0;

    // Draw at 2x scale
    for (int ci = 0; ci < 8; ci++) {
        unsigned char ch = (unsigned char)buf[ci];
        if (ch > 127) ch = '?';
        const uint8_t *glyph = font8x8[ch];
        for (int row = 0; row < FONT_H; row++) {
            uint8_t bits = glyph[row];
            for (int col = 0; col < FONT_W; col++) {
                uint32_t color = (bits & (0x80 >> col)) ? COL_BLACK : COL_WINDOW;
                int px = cx + ci * FONT_W * 3 + col * 3;
                int py = cy + row * 3;
                fill_rect(px, py, 3, 3, color);
            }
        }
    }
}

static void draw_about_content(Window *w) {
    int cx = w->x + BORDER + 10;
    int cy = w->y + TITLE_H + BORDER + 10;

    draw_text(cx, cy, "dEFIant OS v1.0", COL_BLACK, COL_TRANSPARENT);
    draw_text(cx, cy + 16, "A Windows 3.1 Style GUI", COL_BLACK, COL_TRANSPARENT);
    draw_text(cx, cy + 32, "Running on UEFI", COL_BLACK, COL_TRANSPARENT);
    draw_text(cx, cy + 56, "(c) 2026 dEFIant", COL_DKGRAY, COL_TRANSPARENT);
}

static void draw_bootmgr_content(Window *w) {
    int cx = w->x + BORDER + 4;
    int cy = w->y + TITLE_H + BORDER + 4;
    int body_h = w->h - TITLE_H - BORDER * 2 - 8;
    int body_w = w->w - BORDER * 2 - 8;

    // Sunken area for the list
    draw_sunken(cx - 2, cy - 2, body_w + 4, body_h + 4);

    draw_text(cx, cy, "# Boot Entry", COL_BLACK, COL_WHITE);
    draw_text(cx + body_w - 60, cy, "Status", COL_BLACK, COL_WHITE);
    cy += FONT_H + 4;

    int visible = (body_h - FONT_H - 4) / (FONT_H + 2);
    for (int i = 0; i < BootEntryCount && i < visible; i++) {
        int yy = cy + i * (FONT_H + 2);
        uint32_t bg = (i == w->selected) ? COL_TITLE_ACT : COL_WHITE;
        uint32_t fg = (i == w->selected) ? COL_WHITE : COL_BLACK;

        // Row background
        fill_rect(cx, yy, body_w, FONT_H + 1, bg);

        // Number
        char num[4];
        num[0] = '0' + (i + 1) / 10;
        num[1] = '0' + (i + 1) % 10;
        num[2] = 0;
        draw_text(cx + 2, yy, num, fg, COL_TRANSPARENT);

        // Description
        draw_text(cx + 24, yy, BootEntries[i].desc, fg, COL_TRANSPARENT);

        // Active status
        draw_text(cx + body_w - 60, yy, BootEntries[i].active ? "Active" : "Off", fg, COL_TRANSPARENT);
    }

    // Buttons at bottom
    int btn_y = w->y + w->h - BORDER - 22;
    draw_raised(cx, btn_y, 60, 18);
    draw_text(cx + 8, btn_y + 4, "Move Up", COL_BLACK, COL_TRANSPARENT);
    draw_raised(cx + 70, btn_y, 72, 18);
    draw_text(cx + 78, btn_y + 4, "Move Down", COL_BLACK, COL_TRANSPARENT);
    draw_raised(cx + 152, btn_y, 60, 18);
    draw_text(cx + 158, btn_y + 4, "Refresh", COL_BLACK, COL_TRANSPARENT);
}

static void draw_efivars_content(Window *w) {
    int cx = w->x + BORDER + 4;
    int cy = w->y + TITLE_H + BORDER + 4;
    int body_h = w->h - TITLE_H - BORDER * 2 - 8;
    int body_w = w->w - BORDER * 2 - 8;

    // Sunken list area
    draw_sunken(cx - 2, cy - 2, body_w + 4, body_h + 4);

    // Header
    draw_text(cx, cy, "Variable Name", COL_BLACK, COL_WHITE);
    draw_text(cx + 280, cy, "Size", COL_BLACK, COL_WHITE);
    draw_text(cx + 330, cy, "Attr", COL_BLACK, COL_WHITE);
    cy += FONT_H + 4;

    int visible = (body_h - FONT_H - 4) / (FONT_H + 2);
    int start = w->scroll_top;
    if (start < 0) start = 0;

    char count_str[32];
    // Show count in header area
    {
        int n = EfiVarCount;
        int p = 0;
        count_str[p++] = '(';
        if (n >= 100) count_str[p++] = '0' + n / 100;
        if (n >= 10) count_str[p++] = '0' + (n / 10) % 10;
        count_str[p++] = '0' + n % 10;
        count_str[p++] = ' '; count_str[p++] = 'v'; count_str[p++] = 'a';
        count_str[p++] = 'r'; count_str[p++] = 's'; count_str[p++] = ')';
        count_str[p] = 0;
    }
    draw_text(cx + 150, cy - FONT_H - 4, count_str, COL_DKGRAY, COL_TRANSPARENT);

    for (int i = start; i < EfiVarCount && (i - start) < visible; i++) {
        int yy = cy + (i - start) * (FONT_H + 2);
        uint32_t bg = (i == w->selected) ? COL_TITLE_ACT : COL_WHITE;
        uint32_t fg = (i == w->selected) ? COL_WHITE : COL_BLACK;
        fill_rect(cx, yy, body_w, FONT_H + 1, bg);

        // Name (convert CHAR16 to char, truncate)
        char name[36];
        int j = 0;
        while (EfiVars[i].name[j] && j < 35) {
            name[j] = (char)(EfiVars[i].name[j] & 0x7F);
            j++;
        }
        name[j] = 0;
        draw_text(cx + 2, yy, name, fg, COL_TRANSPARENT);

        // Size
        char size_s[8];
        UINTN sz = EfiVars[i].size;
        int p = 0;
        if (sz >= 10000) size_s[p++] = '0' + (sz / 10000) % 10;
        if (sz >= 1000) size_s[p++] = '0' + (sz / 1000) % 10;
        if (sz >= 100) size_s[p++] = '0' + (sz / 100) % 10;
        if (sz >= 10) size_s[p++] = '0' + (sz / 10) % 10;
        size_s[p++] = '0' + sz % 10;
        size_s[p] = 0;
        draw_text(cx + 280, yy, size_s, fg, COL_TRANSPARENT);

        // Attributes
        char attr_s[8] = "---";
        if (EfiVars[i].attrs & EFI_VARIABLE_NON_VOLATILE)       attr_s[0] = 'N';
        if (EfiVars[i].attrs & EFI_VARIABLE_BOOTSERVICE_ACCESS) attr_s[1] = 'B';
        if (EfiVars[i].attrs & EFI_VARIABLE_RUNTIME_ACCESS)     attr_s[2] = 'R';
        attr_s[3] = 0;
        draw_text(cx + 330, yy, attr_s, fg, COL_TRANSPARENT);
    }
}

// ============================================================
// CPU Info data
// ============================================================
static struct {
    char vendor[13];
    char brand[49];
    uint32_t family, model, stepping;
    uint32_t max_leaf;
    bool has_sse, has_sse2, has_sse3, has_ssse3, has_sse41, has_sse42;
    bool has_avx, has_avx2, has_aes, has_fpu, has_mmx;
    uint32_t cache_l1d, cache_l1i, cache_l2, cache_l3; // KB
} CpuInfo;

static void load_cpuinfo(void) {
    uint32_t eax, ebx, ecx, edx;

    // Vendor string (leaf 0)
    cpuid(0, &eax, &ebx, &ecx, &edx);
    CpuInfo.max_leaf = eax;
    my_memcpy(CpuInfo.vendor + 0, &ebx, 4);
    my_memcpy(CpuInfo.vendor + 4, &edx, 4);
    my_memcpy(CpuInfo.vendor + 8, &ecx, 4);
    CpuInfo.vendor[12] = 0;

    // Family/model/stepping (leaf 1)
    cpuid(1, &eax, &ebx, &ecx, &edx);
    CpuInfo.stepping = eax & 0xF;
    CpuInfo.model = ((eax >> 4) & 0xF) | (((eax >> 16) & 0xF) << 4);
    CpuInfo.family = ((eax >> 8) & 0xF) + ((eax >> 20) & 0xFF);

    // Feature flags
    CpuInfo.has_fpu   = (edx >> 0) & 1;
    CpuInfo.has_mmx   = (edx >> 23) & 1;
    CpuInfo.has_sse   = (edx >> 25) & 1;
    CpuInfo.has_sse2  = (edx >> 26) & 1;
    CpuInfo.has_sse3  = (ecx >> 0) & 1;
    CpuInfo.has_ssse3 = (ecx >> 9) & 1;
    CpuInfo.has_sse41 = (ecx >> 19) & 1;
    CpuInfo.has_sse42 = (ecx >> 20) & 1;
    CpuInfo.has_aes   = (ecx >> 25) & 1;
    CpuInfo.has_avx   = (ecx >> 28) & 1;

    // AVX2 (leaf 7)
    if (CpuInfo.max_leaf >= 7) {
        cpuid(7, &eax, &ebx, &ecx, &edx);
        CpuInfo.has_avx2 = (ebx >> 5) & 1;
    }

    // Brand string (leaves 0x80000002-0x80000004)
    cpuid(0x80000000, &eax, &ebx, &ecx, &edx);
    if (eax >= 0x80000004) {
        uint32_t *b = (uint32_t *)CpuInfo.brand;
        cpuid(0x80000002, &b[0], &b[1], &b[2], &b[3]);
        cpuid(0x80000003, &b[4], &b[5], &b[6], &b[7]);
        cpuid(0x80000004, &b[8], &b[9], &b[10], &b[11]);
        CpuInfo.brand[48] = 0;
    } else {
        my_strcpy(CpuInfo.brand, "(unknown)");
    }

    // Cache info (leaf 0x80000005/6 for AMD, leaf 4 for Intel — simplified)
    CpuInfo.cache_l1d = 0; CpuInfo.cache_l1i = 0;
    CpuInfo.cache_l2 = 0; CpuInfo.cache_l3 = 0;
    cpuid(0x80000000, &eax, &ebx, &ecx, &edx);
    if (eax >= 0x80000006) {
        cpuid(0x80000005, &eax, &ebx, &ecx, &edx);
        CpuInfo.cache_l1d = (ecx >> 24) & 0xFF; // KB
        CpuInfo.cache_l1i = (edx >> 24) & 0xFF;
        cpuid(0x80000006, &eax, &ebx, &ecx, &edx);
        CpuInfo.cache_l2 = (ecx >> 16) & 0xFFFF; // KB
        CpuInfo.cache_l3 = ((edx >> 18) & 0x3FFF) * 512; // in 512KB units
    }
}

static void fmt_num(char *buf, uint64_t val) {
    // Format number into buf, return
    if (val == 0) { buf[0] = '0'; buf[1] = 0; return; }
    char tmp[20]; int p = 0;
    while (val > 0) { tmp[p++] = '0' + (val % 10); val /= 10; }
    for (int i = 0; i < p; i++) buf[i] = tmp[p - 1 - i];
    buf[p] = 0;
}

static void fmt_hex64(char *buf, uint64_t val) {
    const char *hex = "0123456789ABCDEF";
    buf[0] = '0'; buf[1] = 'x';
    // Find first non-zero nibble
    int start = 60;
    while (start > 0 && ((val >> start) & 0xF) == 0) start -= 4;
    int p = 2;
    for (int i = start; i >= 0; i -= 4)
        buf[p++] = hex[(val >> i) & 0xF];
    buf[p] = 0;
}

static void fmt_size_mb(char *buf, uint64_t bytes) {
    uint64_t mb = bytes / (1024 * 1024);
    if (mb > 0) {
        fmt_num(buf, mb);
        int l = my_strlen(buf);
        buf[l] = ' '; buf[l+1] = 'M'; buf[l+2] = 'B'; buf[l+3] = 0;
    } else {
        uint64_t kb = bytes / 1024;
        fmt_num(buf, kb);
        int l = my_strlen(buf);
        buf[l] = ' '; buf[l+1] = 'K'; buf[l+2] = 'B'; buf[l+3] = 0;
    }
}

static void draw_cpuinfo_content(Window *w) {
    int cx = w->x + BORDER + 6;
    int cy = w->y + TITLE_H + BORDER + 4;
    int y = cy;
    int lh = FONT_H + 3; // line height

    draw_text(cx, y, "Vendor: ", COL_BLACK, COL_TRANSPARENT);
    draw_text(cx + 64, y, CpuInfo.vendor, COL_TITLE_ACT, COL_TRANSPARENT);
    y += lh;

    draw_text(cx, y, "Brand:", COL_BLACK, COL_TRANSPARENT);
    y += lh;
    // Trim leading spaces from brand
    char *b = CpuInfo.brand;
    while (*b == ' ') b++;
    draw_text(cx + 4, y, b, COL_TITLE_ACT, COL_TRANSPARENT);
    y += lh * 2;

    char buf[32];
    draw_text(cx, y, "Family: ", COL_BLACK, COL_TRANSPARENT);
    fmt_num(buf, CpuInfo.family); draw_text(cx + 64, y, buf, COL_BLACK, COL_TRANSPARENT);
    draw_text(cx + 110, y, "Model: ", COL_BLACK, COL_TRANSPARENT);
    fmt_num(buf, CpuInfo.model); draw_text(cx + 170, y, buf, COL_BLACK, COL_TRANSPARENT);
    draw_text(cx + 210, y, "Step: ", COL_BLACK, COL_TRANSPARENT);
    fmt_num(buf, CpuInfo.stepping); draw_text(cx + 258, y, buf, COL_BLACK, COL_TRANSPARENT);
    y += lh * 2;

    // Features
    draw_text(cx, y, "Features:", COL_BLACK, COL_TRANSPARENT);
    y += lh;
    int fx = cx + 4;
    struct { const char *name; bool has; } feats[] = {
        {"FPU", CpuInfo.has_fpu}, {"MMX", CpuInfo.has_mmx},
        {"SSE", CpuInfo.has_sse}, {"SSE2", CpuInfo.has_sse2},
        {"SSE3", CpuInfo.has_sse3}, {"SSSE3", CpuInfo.has_ssse3},
        {"SSE4.1", CpuInfo.has_sse41}, {"SSE4.2", CpuInfo.has_sse42},
        {"AES", CpuInfo.has_aes}, {"AVX", CpuInfo.has_avx},
        {"AVX2", CpuInfo.has_avx2},
    };
    for (int i = 0; i < 11; i++) {
        uint32_t col = feats[i].has ? 0x00008000 : COL_DKGRAY;
        char label[12];
        my_strcpy(label, feats[i].has ? "[+] " : "[-] ");
        int l = my_strlen(label);
        my_strcpy(label + l, feats[i].name);
        draw_text(fx, y, label, col, COL_TRANSPARENT);
        fx += (my_strlen(feats[i].name) + 5) * FONT_W;
        if (fx > w->x + w->w - 60) { fx = cx + 4; y += lh; }
    }
    y += lh * 2;

    // Cache
    draw_text(cx, y, "Cache:", COL_BLACK, COL_TRANSPARENT);
    y += lh;
    if (CpuInfo.cache_l1d) {
        draw_text(cx + 4, y, "L1 Data: ", COL_BLACK, COL_TRANSPARENT);
        fmt_num(buf, CpuInfo.cache_l1d);
        int l = my_strlen(buf); buf[l] = 'K'; buf[l+1] = 0;
        draw_text(cx + 80, y, buf, COL_BLACK, COL_TRANSPARENT);
        y += lh;
    }
    if (CpuInfo.cache_l2) {
        draw_text(cx + 4, y, "L2:      ", COL_BLACK, COL_TRANSPARENT);
        fmt_num(buf, CpuInfo.cache_l2);
        int l = my_strlen(buf); buf[l] = 'K'; buf[l+1] = 0;
        draw_text(cx + 80, y, buf, COL_BLACK, COL_TRANSPARENT);
        y += lh;
    }
    if (CpuInfo.cache_l3) {
        draw_text(cx + 4, y, "L3:      ", COL_BLACK, COL_TRANSPARENT);
        fmt_num(buf, CpuInfo.cache_l3);
        int l = my_strlen(buf); buf[l] = 'K'; buf[l+1] = 0;
        draw_text(cx + 80, y, buf, COL_BLACK, COL_TRANSPARENT);
    }
}

// ============================================================
// Memory Map data
// ============================================================
#define MAX_MMAP_ENTRIES 128
static struct {
    uint32_t type;
    uint64_t phys_start;
    uint64_t num_pages;
    uint64_t attr;
} MemMapEntries[MAX_MMAP_ENTRIES];
static int MemMapCount = 0;
static uint64_t TotalConventional = 0;
static uint64_t TotalReserved = 0;
static uint64_t TotalAll = 0;

static const char *mem_type_name(uint32_t type) {
    switch (type) {
        case 0:  return "Reserved";
        case 1:  return "LoaderCode";
        case 2:  return "LoaderData";
        case 3:  return "BS Code";
        case 4:  return "BS Data";
        case 5:  return "RT Code";
        case 6:  return "RT Data";
        case 7:  return "Available";
        case 8:  return "Unusable";
        case 9:  return "ACPI Recl";
        case 10: return "ACPI NVS";
        case 11: return "MMIO";
        case 12: return "MMIO Port";
        case 13: return "PalCode";
        case 14: return "Persistent";
        default: return "Unknown";
    }
}

static void load_memmap(void) {
    static uint8_t mmap_buf[8192];
    UINTN mmap_size = sizeof(mmap_buf);
    UINTN map_key, desc_size;
    uint32_t desc_ver;

    EFI_STATUS st = BS->GetMemoryMap(&mmap_size, (EFI_MEMORY_DESCRIPTOR *)mmap_buf,
                                     &map_key, &desc_size, &desc_ver);
    if (st != EFI_SUCCESS) { MemMapCount = 0; return; }

    MemMapCount = 0;
    TotalConventional = 0; TotalReserved = 0; TotalAll = 0;
    uint8_t *ptr = mmap_buf;
    while (ptr < mmap_buf + mmap_size && MemMapCount < MAX_MMAP_ENTRIES) {
        EFI_MEMORY_DESCRIPTOR *d = (EFI_MEMORY_DESCRIPTOR *)ptr;
        MemMapEntries[MemMapCount].type = d->Type;
        MemMapEntries[MemMapCount].phys_start = d->PhysicalStart;
        MemMapEntries[MemMapCount].num_pages = d->NumberOfPages;
        MemMapEntries[MemMapCount].attr = d->Attribute;
        uint64_t bytes = d->NumberOfPages * 4096;
        TotalAll += bytes;
        if (d->Type == 7) TotalConventional += bytes;
        else if (d->Type == 0 || d->Type == 8) TotalReserved += bytes;
        MemMapCount++;
        ptr += desc_size;
    }
}

static void draw_memmap_content(Window *w) {
    int cx = w->x + BORDER + 4;
    int cy = w->y + TITLE_H + BORDER + 4;
    int lh = FONT_H + 2;
    int body_w = w->w - BORDER * 2 - 8;

    // Summary
    char buf[40];
    draw_text(cx, cy, "Total: ", COL_BLACK, COL_TRANSPARENT);
    fmt_size_mb(buf, TotalAll); draw_text(cx + 56, cy, buf, COL_TITLE_ACT, COL_TRANSPARENT);
    draw_text(cx + 160, cy, "Avail: ", COL_BLACK, COL_TRANSPARENT);
    fmt_size_mb(buf, TotalConventional); draw_text(cx + 216, cy, buf, 0x00008000, COL_TRANSPARENT);
    cy += lh + 4;

    // Column headers
    draw_sunken(cx - 2, cy - 2, body_w + 4, w->h - TITLE_H - BORDER * 2 - lh - 12);
    draw_text(cx, cy, "Address", COL_BLACK, COL_WHITE);
    draw_text(cx + 140, cy, "Size", COL_BLACK, COL_WHITE);
    draw_text(cx + 210, cy, "Type", COL_BLACK, COL_WHITE);
    cy += lh + 2;

    int visible = (w->h - TITLE_H - BORDER * 2 - 30 - lh) / lh;
    int start = w->scroll_top;
    for (int i = start; i < MemMapCount && (i - start) < visible; i++) {
        int yy = cy + (i - start) * lh;
        uint32_t fg = COL_BLACK;
        uint32_t bg = COL_WHITE;
        if (MemMapEntries[i].type == 7) fg = 0x00008000; // green for available
        if (i == w->selected) { bg = COL_TITLE_ACT; fg = COL_WHITE; }
        fill_rect(cx, yy, body_w, FONT_H + 1, bg);

        fmt_hex64(buf, MemMapEntries[i].phys_start);
        draw_text(cx + 2, yy, buf, fg, COL_TRANSPARENT);

        fmt_size_mb(buf, MemMapEntries[i].num_pages * 4096);
        draw_text(cx + 140, yy, buf, fg, COL_TRANSPARENT);

        draw_text(cx + 210, yy, mem_type_name(MemMapEntries[i].type), fg, COL_TRANSPARENT);
    }
}

// ============================================================
// Disk Info data
// ============================================================
#define MAX_DISKS 16
static struct {
    uint64_t   size_bytes;
    uint32_t   block_size;
    uint64_t   last_block;
    bool       removable;
    bool       readonly;
    bool       present;
    bool       hidden;
    int        index;
    EFI_HANDLE handle;
} DiskInfos[MAX_DISKS];
static int DiskCount = 0;

static void load_diskinfo(void) {
    EFI_GUID bio_guid = EFI_BLOCK_IO_PROTOCOL_GUID;
    UINTN handle_count = 0;
    EFI_HANDLE *handles = NULL;

    EFI_STATUS st = BS->LocateHandleBuffer(2, &bio_guid, NULL, &handle_count, &handles);
    if (st != EFI_SUCCESS) { DiskCount = 0; return; }

    DiskCount = 0;
    for (UINTN i = 0; i < handle_count && DiskCount < MAX_DISKS; i++) {
        EFI_BLOCK_IO_PROTOCOL *bio;
        st = BS->HandleProtocol(handles[i], &bio_guid, (void **)&bio);
        if (st != EFI_SUCCESS || !bio->Media) continue;
        // Skip partitions — only show whole disks
        if (bio->Media->LogicalPartition) continue;

        DiskInfos[DiskCount].block_size = bio->Media->BlockSize;
        DiskInfos[DiskCount].last_block = bio->Media->LastBlock;
        DiskInfos[DiskCount].size_bytes = (bio->Media->LastBlock + 1) * (uint64_t)bio->Media->BlockSize;
        DiskInfos[DiskCount].removable = bio->Media->RemovableMedia;
        DiskInfos[DiskCount].readonly = bio->Media->ReadOnly;
        DiskInfos[DiskCount].present = bio->Media->MediaPresent;
        DiskInfos[DiskCount].hidden = false;
        DiskInfos[DiskCount].index = DiskCount;
        DiskInfos[DiskCount].handle = handles[i];
        DiskCount++;
    }
    if (handles) BS->FreePool(handles);
}

static void hide_disk(int idx) {
    if (idx < 0 || idx >= DiskCount || DiskInfos[idx].hidden) return;
    // Disconnect all drivers from this handle — hides it from future boot
    BS->DisconnectController(DiskInfos[idx].handle, NULL, NULL);
    DiskInfos[idx].hidden = true;
}

static void unhide_disk(int idx) {
    if (idx < 0 || idx >= DiskCount || !DiskInfos[idx].hidden) return;
    // Reconnect drivers
    BS->ConnectController(DiskInfos[idx].handle, NULL, NULL, true);
    DiskInfos[idx].hidden = false;
}

// RAM disk via EFI_RAM_DISK_PROTOCOL — shows up as a real block device
static uint64_t RamdiskAddr = 0;
static uint64_t RamdiskSize = 0;
static bool     RamdiskCreated = false;

static void write16(uint8_t *p, uint16_t v) { p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF; }
static void write32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

static void format_fat32(uint8_t *buf, UINTN size) {
    uint32_t sector_size = 512;
    uint32_t total_sectors = (uint32_t)(size / sector_size);
    uint32_t reserved_sectors = 32;   // standard for FAT32
    uint32_t num_fats = 2;
    uint32_t sectors_per_cluster = 8; // 4KB clusters (8 * 512)
    // FAT32: no fixed root dir entries
    uint32_t data_sectors = total_sectors - reserved_sectors;
    // FAT size: each cluster needs 4 bytes in FAT
    uint32_t total_clusters = data_sectors / sectors_per_cluster; // approximate
    uint32_t fat_sectors = (total_clusters * 4 + sector_size - 1) / sector_size;
    // Recalculate with FAT space subtracted
    data_sectors = total_sectors - reserved_sectors - num_fats * fat_sectors;
    total_clusters = data_sectors / sectors_per_cluster;
    uint32_t root_cluster = 2; // first data cluster holds root dir

    // Boot sector (sector 0)
    uint8_t *bpb = buf;
    bpb[0] = 0xEB; bpb[1] = 0x58; bpb[2] = 0x90; // jump
    my_memcpy(bpb + 3, "DEFIANT ", 8);
    write16(bpb + 11, sector_size);                  // BytsPerSec
    bpb[13] = sectors_per_cluster;                   // SecPerClus
    write16(bpb + 14, reserved_sectors);             // RsvdSecCnt
    bpb[16] = num_fats;                              // NumFATs
    write16(bpb + 17, 0);                            // RootEntCnt = 0 for FAT32
    write16(bpb + 19, 0);                            // TotSec16 = 0 for FAT32
    bpb[21] = 0xF8;                                  // Media
    write16(bpb + 22, 0);                            // FATSz16 = 0 for FAT32
    write16(bpb + 24, 63);                           // SecPerTrk
    write16(bpb + 26, 255);                          // NumHeads
    write32(bpb + 28, 0);                            // HiddSec
    write32(bpb + 32, total_sectors);                // TotSec32
    // FAT32-specific BPB (offset 36+)
    write32(bpb + 36, fat_sectors);                  // FATSz32
    write16(bpb + 40, 0);                            // ExtFlags
    write16(bpb + 42, 0);                            // FSVer
    write32(bpb + 44, root_cluster);                 // RootClus
    write16(bpb + 48, 1);                            // FSInfo sector
    write16(bpb + 50, 6);                            // BkBootSec
    // offset 52..63: reserved (zero)
    bpb[64] = 0x80;                                  // DrvNum
    bpb[66] = 0x29;                                  // BootSig
    write32(bpb + 67, 0x04030201);                   // VolID
    my_memcpy(bpb + 71, "DEFIANT    ", 11);          // VolLab
    my_memcpy(bpb + 82, "FAT32   ", 8);             // FilSysType
    bpb[510] = 0x55; bpb[511] = 0xAA;

    // FSInfo sector (sector 1)
    uint8_t *fsi = buf + sector_size;
    write32(fsi + 0, 0x41615252);                    // LeadSig
    write32(fsi + 484, 0x61417272);                  // StrucSig
    write32(fsi + 488, total_clusters - 1);          // Free_Count
    write32(fsi + 492, 3);                           // Nxt_Free (next after root dir cluster)
    fsi[510] = 0x55; fsi[511] = 0xAA;

    // Backup boot sector at sector 6
    my_memcpy(buf + 6 * sector_size, buf, sector_size);
    // Backup FSInfo at sector 7
    my_memcpy(buf + 7 * sector_size, fsi, sector_size);

    // FAT1 (starts at reserved_sectors)
    uint8_t *fat1 = buf + reserved_sectors * sector_size;
    write32(fat1 + 0, 0x0FFFFFF8);   // FAT[0]: media type
    write32(fat1 + 4, 0x0FFFFFFF);   // FAT[1]: end of chain marker
    write32(fat1 + 8, 0x0FFFFFFF);   // FAT[2]: root dir cluster (end of chain = 1 cluster)

    // FAT2 (copy of FAT1)
    uint8_t *fat2 = fat1 + fat_sectors * sector_size;
    my_memcpy(fat2, fat1, 12);

    // Root directory (cluster 2 = first data cluster)
    uint32_t data_start = reserved_sectors + num_fats * fat_sectors;
    uint8_t *rootdir = buf + data_start * sector_size;
    // Volume label entry
    my_memcpy(rootdir, "DEFIANT    ", 11);
    rootdir[11] = 0x08; // volume label attribute
}

// ---- RAM disk Block I/O implementation ----
static uint8_t *RamdiskBuf = NULL;

static EFI_STATUS EFIAPI ramdisk_reset(EFI_BLOCK_IO_PROTOCOL *This __attribute__((unused)), bool Ext __attribute__((unused))) {
    return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI ramdisk_read_blocks(
    EFI_BLOCK_IO_PROTOCOL *This __attribute__((unused)),
    uint32_t MediaId __attribute__((unused)),
    uint64_t LBA, UINTN BufferSize, void *Buffer
) {
    if (!RamdiskBuf) return 0x8000000000000003ULL; // DEVICE_ERROR
    my_memcpy(Buffer, RamdiskBuf + LBA * 512, BufferSize);
    return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI ramdisk_write_blocks(
    EFI_BLOCK_IO_PROTOCOL *This __attribute__((unused)),
    uint32_t MediaId __attribute__((unused)),
    uint64_t LBA, UINTN BufferSize, void *Buffer
) {
    if (!RamdiskBuf) return 0x8000000000000003ULL;
    my_memcpy(RamdiskBuf + LBA * 512, Buffer, BufferSize);
    return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI ramdisk_flush(EFI_BLOCK_IO_PROTOCOL *This __attribute__((unused))) {
    return EFI_SUCCESS;
}

static EFI_BLOCK_IO_MEDIA RamdiskMedia;
static EFI_BLOCK_IO_PROTOCOL RamdiskBlockIO = {
    0x00020001, // Revision 2.1
    &RamdiskMedia,
    ramdisk_reset,
    ramdisk_read_blocks,
    (void*)ramdisk_write_blocks,
    (void*)ramdisk_flush
};

// Simple device path for the RAM disk: vendor + end
static struct {
    uint8_t v_type; uint8_t v_subtype; uint8_t v_len[2]; EFI_GUID v_guid;
    uint8_t e_type; uint8_t e_subtype; uint8_t e_len[2];
} __attribute__((packed)) RamdiskDP = {
    0x04, 0x03, { 20, 0 },
    {0xAA550002, 0xBEEF, 0xCAFE, {0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08}},
    0x7F, 0xFF, { 4, 0 }
};

static EFI_HANDLE RamdiskHandle = NULL;

static void create_ramdisk(UINTN size_kb) {
    UINTN size_bytes = size_kb * 1024;
    UINTN pages = (size_bytes + 4095) / 4096;
    uint64_t addr = 0;

    // Allocate as EfiReservedMemoryType (type 0) — persists after ExitBootServices
    // Linux will not reclaim this memory
    EFI_STATUS st = BS->AllocatePages(0, 0, pages, &addr);
    if (st != EFI_SUCCESS) return;

    RamdiskBuf = (uint8_t*)(uintptr_t)addr;
    RamdiskSize = pages * 4096;
    RamdiskAddr = addr;

    my_memset(RamdiskBuf, 0, RamdiskSize);
    format_fat32(RamdiskBuf, RamdiskSize);

    // Install Block I/O for UEFI-side access (file manager, etc.)
    RamdiskMedia.Revision = 0;
    RamdiskMedia.MediaId = 0xAA55;
    RamdiskMedia.RemovableMedia = 0;
    RamdiskMedia.MediaPresent = 1;
    RamdiskMedia.LogicalPartition = 0;
    RamdiskMedia.ReadOnly = 0;
    RamdiskMedia.WriteCaching = 0;
    RamdiskMedia.BlockSize = 512;
    RamdiskMedia.IoAlign = 0;
    RamdiskMedia.LastBlock = (RamdiskSize / 512) - 1;

    RamdiskHandle = NULL;
    EFI_GUID bio_guid = EFI_BLOCK_IO_PROTOCOL_GUID;
    EFI_GUID dp_guid = EFI_DEVICE_PATH_PROTOCOL_GUID;
    BS->InstallProtocolInterface(&RamdiskHandle, &dp_guid, 0, &RamdiskDP);
    BS->InstallProtocolInterface(&RamdiskHandle, &bio_guid, 0, &RamdiskBlockIO);
    BS->ConnectController(RamdiskHandle, NULL, NULL, true);

    // Try to open the ramdisk's filesystem
    // Attempt 1: check if ConnectController installed SimpleFileSystem on our handle
    {
        EFI_GUID fs_guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
        EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *rdfs = NULL;
        if (BS->HandleProtocol(RamdiskHandle, &fs_guid, (void**)&rdfs) == EFI_SUCCESS && rdfs) {
            rdfs->OpenVolume(rdfs, &RamdiskRootDir);
        }
    }
    // Attempt 2: if that didn't work, the FAT driver may have created a child handle
    // Scan all SimpleFileSystem handles and find the new one
    if (!RamdiskRootDir) {
        EFI_GUID fs_guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
        UINTN hcount = 0;
        EFI_HANDLE *hlist = NULL;
        if (BS->LocateHandleBuffer(2, &fs_guid, NULL, &hcount, &hlist) == EFI_SUCCESS) {
            // The last handle is likely the one the FAT driver just created
            for (UINTN i = 0; i < hcount; i++) {
                // Check if this handle's Block I/O parent is our ramdisk
                EFI_GUID bio_guid = EFI_BLOCK_IO_PROTOCOL_GUID;
                EFI_BLOCK_IO_PROTOCOL *bio = NULL;
                if (BS->HandleProtocol(hlist[i], &bio_guid, (void**)&bio) == EFI_SUCCESS) {
                    if (bio == &RamdiskBlockIO || (bio->Media && bio->Media->MediaId == 0xAA55)) {
                        EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *rdfs = NULL;
                        BS->HandleProtocol(hlist[i], &fs_guid, (void**)&rdfs);
                        if (rdfs) rdfs->OpenVolume(rdfs, &RamdiskRootDir);
                        break;
                    }
                }
            }
            BS->FreePool(hlist);
        }
    }
    // Attempt 3: if still nothing, implement minimal direct FAT32 read/write on the buffer
    if (!RamdiskRootDir && RamdiskBuf) {
        // Create our own SimpleFileSystem-like access via a wrapper
        // that reads/writes the FAT32 buffer directly.
        // For now, create a minimal EFI_FILE_PROTOCOL that wraps our buffer.
        // We'll implement a simple approach: provide Open/Read/Write/Close
        // that operate on the FAT32 root directory in RamdiskBuf.
    }

    // Write EFI variable with address + size so Linux can find it
    // Linux reads via: /sys/firmware/efi/efivars/dEFIantRamdisk-aa550001-beef-cafe-0102-030405060708
    EFI_GUID ag_guid = {0xAA550001, 0xBEEF, 0xCAFE, {0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08}};
    struct { uint64_t a; uint64_t s; } rd_info = { addr, RamdiskSize };
    ST->RuntimeServices->SetVariable(
        u"dEFIantRamdisk", &ag_guid,
        EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
        sizeof(rd_info), &rd_info);

    RamdiskCreated = true;
}

static void draw_diskinfo_content(Window *w) {
    int cx = w->x + BORDER + 6;
    int cy = w->y + TITLE_H + BORDER + 4;
    int lh = FONT_H + 3;
    int body_w = w->w - BORDER * 2 - 12;
    char buf[40];

    draw_text(cx, cy, "Block I/O Devices:", COL_BLACK, COL_TRANSPARENT);

    // RAM disk status
    if (RamdiskCreated) {
        draw_text(cx + 160, cy, "RAMdisk: ", COL_BLACK, COL_TRANSPARENT);
        fmt_size_mb(buf, RamdiskSize);
        draw_text(cx + 232, cy, buf, 0x00008000, COL_TRANSPARENT);
    }
    cy += lh + 4;

    if (DiskCount == 0) {
        draw_text(cx, cy, "No block devices found", COL_DKGRAY, COL_TRANSPARENT);
        return;
    }

    int sel = w->selected;

    for (int i = 0; i < DiskCount; i++) {
        int yy = cy + i * (lh * 4 + 8);
        if (yy + lh * 4 > w->y + w->h - BORDER - 24) break;

        uint32_t hdr_bg = (i == sel) ? COL_TITLE_ACT : COL_DKGRAY;

        // Disk header
        draw_sunken(cx - 2, yy - 2, body_w + 4, lh * 3 + 8);
        char hdr[20] = "Disk ";
        hdr[5] = '0' + i;
        hdr[6] = 0;
        draw_text(cx + 2, yy, hdr, COL_WHITE, hdr_bg);
        fill_rect(cx + 50, yy, body_w - 50, FONT_H, hdr_bg);

        // Status flags
        char flags[48] = "";
        int fp = 0;
        if (DiskInfos[i].hidden) { my_strcpy(flags, "[HIDDEN] "); fp = 9; }
        if (DiskInfos[i].removable) { my_strcpy(flags + fp, "Removable "); fp = my_strlen(flags); }
        if (DiskInfos[i].readonly) { my_strcpy(flags + fp, "RO "); fp = my_strlen(flags); }
        if (!DiskInfos[i].present) { my_strcpy(flags + fp, "NO MEDIA"); }
        uint32_t flag_col = DiskInfos[i].hidden ? COL_RED : COL_WHITE;
        draw_text(cx + 54, yy, flags, flag_col, COL_TRANSPARENT);
        yy += lh;

        // Size
        draw_text(cx + 4, yy, "Size: ", COL_BLACK, COL_TRANSPARENT);
        uint64_t sz = DiskInfos[i].size_bytes;
        if (sz >= 1024ULL * 1024 * 1024) {
            uint64_t gb = sz / (1024ULL * 1024 * 1024);
            uint64_t mb_frac = (sz / (1024ULL * 1024)) % 1024;
            fmt_num(buf, gb);
            int l = my_strlen(buf);
            buf[l] = '.'; buf[l+1] = '0' + (mb_frac * 10 / 1024); buf[l+2] = ' ';
            buf[l+3] = 'G'; buf[l+4] = 'B'; buf[l+5] = 0;
        } else {
            fmt_size_mb(buf, sz);
        }
        draw_text(cx + 52, yy, buf, COL_BLACK, COL_TRANSPARENT);
        yy += lh;

        // Block info
        draw_text(cx + 4, yy, "Block: ", COL_BLACK, COL_TRANSPARENT);
        fmt_num(buf, DiskInfos[i].block_size);
        int l = my_strlen(buf);
        buf[l] = 'B'; buf[l+1] = 0;
        draw_text(cx + 60, yy, buf, COL_BLACK, COL_TRANSPARENT);
        draw_text(cx + 120, yy, "Blocks: ", COL_BLACK, COL_TRANSPARENT);
        fmt_num(buf, DiskInfos[i].last_block + 1);
        draw_text(cx + 184, yy, buf, COL_BLACK, COL_TRANSPARENT);
    }

    // Buttons at bottom
    int btn_y = w->y + w->h - BORDER - 22;
    if (sel >= 0 && sel < DiskCount) {
        if (!DiskInfos[sel].hidden) {
            draw_raised(cx, btn_y, 72, 18);
            draw_text(cx + 6, btn_y + 4, "Hide Disk", COL_BLACK, COL_TRANSPARENT);
        } else {
            draw_raised(cx, btn_y, 72, 18);
            draw_text(cx + 4, btn_y + 4, "Show Disk", COL_BLACK, COL_TRANSPARENT);
        }
    }
    draw_raised(cx + 82, btn_y, 72, 18);
    draw_text(cx + 90, btn_y + 4, "Refresh", COL_BLACK, COL_TRANSPARENT);

    if (!RamdiskCreated) {
        draw_raised(cx + 164, btn_y, 100, 18);
        draw_text(cx + 170, btn_y + 4, "Create RAMdisk", COL_BLACK, COL_TRANSPARENT);
    }
}

// ============================================================
// USB Device Info
// ============================================================
#define MAX_USB_DEVS 32
static struct {
    uint16_t vid, pid;
    uint16_t bcd_usb;
    uint8_t  dev_class, dev_subclass, dev_protocol;
    uint8_t  iface_class, iface_subclass, iface_protocol;
    char     manufacturer[40];
    char     product[40];
} UsbDevs[MAX_USB_DEVS];
static int UsbDevCount = 0;

static const char *usb_class_name(uint8_t cls, uint8_t sub) {
    switch (cls) {
        case 0x00: return "Unspecified";
        case 0x01: return "Audio";
        case 0x02: return "Communications";
        case 0x03: return sub == 1 ? "Keyboard/Mouse" : "HID";
        case 0x05: return "Physical";
        case 0x06: return "Image";
        case 0x07: return "Printer";
        case 0x08: return "Mass Storage";
        case 0x09: return "Hub";
        case 0x0A: return "CDC-Data";
        case 0x0B: return "Smart Card";
        case 0x0E: return "Video";
        case 0x0F: return "Healthcare";
        case 0xDC: return "Diagnostic";
        case 0xE0: return sub == 1 ? "Bluetooth" : "Wireless";
        case 0xEF: return "Misc";
        case 0xFE: return "App-specific";
        case 0xFF: return "Vendor";
        default:   return "Unknown";
    }
}

static void load_usbinfo(void) {
    UsbDevCount = 0;
    EFI_GUID guid = EFI_USB_IO_PROTOCOL_GUID;
    UINTN count = 0;
    EFI_HANDLE *handles = NULL;

    if (BS->LocateHandleBuffer(2, &guid, NULL, &count, &handles) != EFI_SUCCESS)
        return;

    for (UINTN i = 0; i < count && UsbDevCount < MAX_USB_DEVS; i++) {
        EFI_USB_IO_PROTOCOL *usb;
        if (BS->HandleProtocol(handles[i], &guid, (void**)&usb) != EFI_SUCCESS)
            continue;

        EFI_USB_DEVICE_DESCRIPTOR dd;
        if (usb->UsbGetDeviceDescriptor(usb, &dd) != EFI_SUCCESS)
            continue;

        int idx = UsbDevCount;
        UsbDevs[idx].vid = dd.IdVendor;
        UsbDevs[idx].pid = dd.IdProduct;
        UsbDevs[idx].bcd_usb = dd.BcdUSB;
        UsbDevs[idx].dev_class = dd.DeviceClass;
        UsbDevs[idx].dev_subclass = dd.DeviceSubClass;
        UsbDevs[idx].dev_protocol = dd.DeviceProtocol;

        // Interface descriptor for class info
        EFI_USB_INTERFACE_DESCRIPTOR id;
        if (usb->UsbGetInterfaceDescriptor(usb, &id) == EFI_SUCCESS) {
            UsbDevs[idx].iface_class = id.InterfaceClass;
            UsbDevs[idx].iface_subclass = id.InterfaceSubClass;
            UsbDevs[idx].iface_protocol = id.InterfaceProtocol;
        }

        // Try to get manufacturer string
        UsbDevs[idx].manufacturer[0] = 0;
        if (dd.StrManufacturer) {
            CHAR16 *s = NULL;
            if (usb->UsbGetStringDescriptor(usb, 0x0409, dd.StrManufacturer, &s) == EFI_SUCCESS && s) {
                int j = 0;
                while (s[j] && j < 39) { UsbDevs[idx].manufacturer[j] = (char)(s[j] & 0x7F); j++; }
                UsbDevs[idx].manufacturer[j] = 0;
                BS->FreePool(s);
            }
        }

        // Try to get product string
        UsbDevs[idx].product[0] = 0;
        if (dd.StrProduct) {
            CHAR16 *s = NULL;
            if (usb->UsbGetStringDescriptor(usb, 0x0409, dd.StrProduct, &s) == EFI_SUCCESS && s) {
                int j = 0;
                while (s[j] && j < 39) { UsbDevs[idx].product[j] = (char)(s[j] & 0x7F); j++; }
                UsbDevs[idx].product[j] = 0;
                BS->FreePool(s);
            }
        }

        UsbDevCount++;
    }
    if (handles) BS->FreePool(handles);
}

static void fmt_hex16(char *buf, uint16_t val) {
    const char *h = "0123456789ABCDEF";
    buf[0] = h[(val >> 12) & 0xF];
    buf[1] = h[(val >> 8) & 0xF];
    buf[2] = h[(val >> 4) & 0xF];
    buf[3] = h[val & 0xF];
    buf[4] = 0;
}

static void draw_usbinfo_content(Window *w) {
    int cx = w->x + BORDER + 6;
    int cy = w->y + TITLE_H + BORDER + 4;
    int lh = FONT_H + 3;
    int body_w = w->w - BORDER * 2 - 12;

    char hdr[16];
    fmt_num(hdr, UsbDevCount);
    int hl = my_strlen(hdr);
    my_strcpy(hdr + hl, " USB devices");
    draw_text(cx, cy, hdr, COL_BLACK, COL_TRANSPARENT);
    cy += lh + 4;

    if (UsbDevCount == 0) {
        draw_text(cx, cy, "No USB devices found.", COL_DKGRAY, COL_TRANSPARENT);
        return;
    }

    for (int i = 0; i < UsbDevCount; i++) {
        int yy = cy + i * (lh * 2 + 4);
        if (yy + lh * 2 > w->y + w->h - BORDER - 4) break;

        // VID:PID
        char vid[5], pid[5];
        fmt_hex16(vid, UsbDevs[i].vid);
        fmt_hex16(pid, UsbDevs[i].pid);
        char line[80];
        int p = 0;
        line[p++] = '#';
        if (i >= 9) line[p++] = '0' + (i + 1) / 10;
        line[p++] = '0' + (i + 1) % 10;
        line[p++] = ' ';
        for (int j = 0; j < 4; j++) line[p++] = vid[j];
        line[p++] = ':';
        for (int j = 0; j < 4; j++) line[p++] = pid[j];
        line[p++] = ' ';
        line[p++] = ' ';

        // Class name (use interface class if device class is 0)
        uint8_t cls = UsbDevs[i].dev_class ? UsbDevs[i].dev_class : UsbDevs[i].iface_class;
        uint8_t sub = UsbDevs[i].dev_class ? UsbDevs[i].dev_subclass : UsbDevs[i].iface_subclass;
        const char *cn = usb_class_name(cls, sub);
        while (*cn && p < 78) line[p++] = *cn++;
        line[p] = 0;

        // USB version
        char uver[8];
        uver[0] = 'U'; uver[1] = 'S'; uver[2] = 'B';
        uver[3] = '0' + ((UsbDevs[i].bcd_usb >> 8) & 0xF);
        uver[4] = '.';
        uver[5] = '0' + ((UsbDevs[i].bcd_usb >> 4) & 0xF);
        uver[6] = 0;

        draw_sunken(cx - 2, yy - 1, body_w + 4, lh * 2 + 2);
        draw_text(cx, yy, line, COL_BLACK, COL_WHITE);
        draw_text(cx + body_w - 52, yy, uver, COL_DKGRAY, COL_WHITE);

        // Product / manufacturer
        char desc[80] = "";
        int dp = 0;
        if (UsbDevs[i].manufacturer[0]) {
            const char *m = UsbDevs[i].manufacturer;
            while (*m && dp < 38) desc[dp++] = *m++;
            desc[dp++] = ' ';
        }
        if (UsbDevs[i].product[0]) {
            const char *pr = UsbDevs[i].product;
            while (*pr && dp < 78) desc[dp++] = *pr++;
        }
        desc[dp] = 0;
        if (dp > 0) {
            draw_text(cx + 4, yy + lh, desc, COL_DKGRAY, COL_WHITE);
        }
    }
}

// ============================================================
// Network Info data
// ============================================================
#define MAX_NICS 16
static struct {
    uint8_t  mac[6];
    uint32_t state;       // 0=Stopped, 1=Started, 2=Initialized
    uint8_t  media_present;
    uint32_t max_packet;
    uint8_t  if_type;
} NicInfos[MAX_NICS];
static int NicCount = 0;

static void load_netinfo(void) {
    NicCount = 0;
    EFI_GUID guid = EFI_SIMPLE_NETWORK_PROTOCOL_GUID;
    UINTN count = 0;
    EFI_HANDLE *handles = NULL;

    if (BS->LocateHandleBuffer(2, &guid, NULL, &count, &handles) != EFI_SUCCESS)
        return;

    for (UINTN i = 0; i < count && NicCount < MAX_NICS; i++) {
        EFI_SIMPLE_NETWORK_PROTOCOL *snp;
        if (BS->HandleProtocol(handles[i], &guid, (void**)&snp) != EFI_SUCCESS)
            continue;
        if (!snp->Mode) continue;

        int idx = NicCount;
        my_memcpy(NicInfos[idx].mac, snp->Mode->CurrentAddress, 6);
        NicInfos[idx].state = snp->Mode->State;
        NicInfos[idx].media_present = snp->Mode->MediaPresent;
        NicInfos[idx].max_packet = snp->Mode->MaxPacketSize;
        NicInfos[idx].if_type = snp->Mode->IfType;
        NicCount++;
    }
    if (handles) BS->FreePool(handles);
}

static void fmt_mac(char *buf, const uint8_t *mac) {
    const char *h = "0123456789ABCDEF";
    for (int i = 0; i < 6; i++) {
        buf[i * 3] = h[(mac[i] >> 4) & 0xF];
        buf[i * 3 + 1] = h[mac[i] & 0xF];
        buf[i * 3 + 2] = (i < 5) ? ':' : 0;
    }
    buf[17] = 0;
}

static const char *nic_state_name(uint32_t state) {
    switch (state) {
        case 0: return "Stopped";
        case 1: return "Started";
        case 2: return "Initialized";
        default: return "Unknown";
    }
}

static void draw_netinfo_content(Window *w) {
    int cx = w->x + BORDER + 6;
    int cy = w->y + TITLE_H + BORDER + 4;
    int lh = FONT_H + 3;
    int body_w = w->w - BORDER * 2 - 12;

    char hdr[32];
    fmt_num(hdr, NicCount);
    int hl = my_strlen(hdr);
    my_strcpy(hdr + hl, " NIC(s) found");
    draw_text(cx, cy, hdr, COL_BLACK, COL_TRANSPARENT);
    cy += lh + 4;

    if (NicCount == 0) {
        draw_text(cx, cy, "No network interfaces found.", COL_DKGRAY, COL_TRANSPARENT);
        return;
    }

    int start = w->scroll_top;
    if (start < 0) start = 0;

    for (int i = start; i < NicCount; i++) {
        int yy = cy + (i - start) * (lh * 4 + 8);
        if (yy + lh * 4 > w->y + w->h - BORDER - 4) break;

        // NIC header
        draw_sunken(cx - 2, yy - 1, body_w + 4, lh * 3 + 6);

        char label[16] = "NIC #";
        label[5] = '0' + i;
        label[6] = 0;
        uint32_t hdr_bg = (i == w->selected) ? COL_TITLE_ACT : COL_DKGRAY;
        draw_text(cx + 2, yy, label, COL_WHITE, hdr_bg);
        fill_rect(cx + 50, yy, body_w - 50, FONT_H, hdr_bg);

        // State and link
        const char *sn = nic_state_name(NicInfos[i].state);
        draw_text(cx + 54, yy, sn, COL_WHITE, COL_TRANSPARENT);

        const char *link = NicInfos[i].media_present ? "Link: UP" : "Link: DOWN";
        uint32_t link_col = NicInfos[i].media_present ? 0x00008000 : COL_RED;
        draw_text(cx + body_w - 72, yy, link, link_col, COL_TRANSPARENT);
        yy += lh;

        // MAC address
        char mac_str[20];
        fmt_mac(mac_str, NicInfos[i].mac);
        draw_text(cx + 4, yy, "MAC: ", COL_BLACK, COL_TRANSPARENT);
        draw_text(cx + 44, yy, mac_str, COL_TITLE_ACT, COL_TRANSPARENT);
        yy += lh;

        // Max packet size
        char pkt[16];
        draw_text(cx + 4, yy, "MaxPkt: ", COL_BLACK, COL_TRANSPARENT);
        fmt_num(pkt, NicInfos[i].max_packet);
        draw_text(cx + 68, yy, pkt, COL_BLACK, COL_TRANSPARENT);

        // Interface type
        char iftype[16] = "Type: ";
        if (NicInfos[i].if_type == 1) my_strcpy(iftype + 6, "Ethernet");
        else { iftype[6] = '0' + NicInfos[i].if_type; iftype[7] = 0; }
        draw_text(cx + 160, yy, iftype, COL_DKGRAY, COL_TRANSPARENT);
    }
}

// ============================================================
// Secure Boot Key Viewer data
// ============================================================
#define MAX_SECBOOT_LINES 64
static struct {
    char text[60];
    uint32_t color;
} SecBootLines[MAX_SECBOOT_LINES];
static int SecBootLineCount = 0;

static bool guid_eq(const EFI_GUID *a, const EFI_GUID *b) {
    return a->Data1 == b->Data1 && a->Data2 == b->Data2 &&
           a->Data3 == b->Data3 &&
           a->Data4[0] == b->Data4[0] && a->Data4[1] == b->Data4[1] &&
           a->Data4[2] == b->Data4[2] && a->Data4[3] == b->Data4[3] &&
           a->Data4[4] == b->Data4[4] && a->Data4[5] == b->Data4[5] &&
           a->Data4[6] == b->Data4[6] && a->Data4[7] == b->Data4[7];
}

static void sb_add_line(const char *text, uint32_t color) {
    if (SecBootLineCount >= MAX_SECBOOT_LINES) return;
    int i = 0;
    while (text[i] && i < 59) { SecBootLines[SecBootLineCount].text[i] = text[i]; i++; }
    SecBootLines[SecBootLineCount].text[i] = 0;
    SecBootLines[SecBootLineCount].color = color;
    SecBootLineCount++;
}

static const char *sig_type_name(const EFI_GUID *type) {
    EFI_GUID x509 = EFI_CERT_X509_GUID;
    EFI_GUID sha256 = EFI_CERT_SHA256_GUID;
    EFI_GUID rsa2048 = EFI_CERT_RSA2048_GUID;
    if (guid_eq(type, &x509)) return "X.509";
    if (guid_eq(type, &sha256)) return "SHA-256";
    if (guid_eq(type, &rsa2048)) return "RSA-2048";
    return "Unknown";
}

// Try to extract Common Name from DER-encoded X.509 certificate data
static void extract_cn(const uint8_t *data, uint32_t len, char *out, int out_max) {
    out[0] = 0;
    // Search for OID 2.5.4.3 (id-at-commonName) = 55 04 03
    for (uint32_t i = 0; i + 5 < len; i++) {
        if (data[i] == 0x55 && data[i+1] == 0x04 && data[i+2] == 0x03) {
            // Next should be a string tag (UTF8String=0x0C, PrintableString=0x13, etc.)
            uint32_t j = i + 3;
            if (j >= len) break;
            uint8_t tag = data[j++];
            if (tag != 0x0C && tag != 0x13 && tag != 0x16) break;
            if (j >= len) break;
            uint8_t slen = data[j++];
            if (slen > 127) break; // skip multi-byte lengths
            if (j + slen > len) break;
            int k = 0;
            while (k < (int)slen && k < out_max - 1) {
                out[k] = (char)data[j + k];
                k++;
            }
            out[k] = 0;
            return;
        }
    }
    my_strcpy(out, "(no CN)");
}

static void parse_sig_db(const char *db_name, CHAR16 *var_name, EFI_GUID *var_guid) {
    static uint8_t data[4096];
    UINTN data_size = sizeof(data);
    EFI_STATUS st = ST->RuntimeServices->GetVariable(var_name, var_guid, NULL, &data_size, data);
    if (st != EFI_SUCCESS) {
        char line[60];
        int p = 0;
        line[p++] = ' '; line[p++] = ' ';
        const char *n = db_name;
        while (*n && p < 20) line[p++] = *n++;
        my_strcpy(line + p, ": not present");
        sb_add_line(line, COL_DKGRAY);
        return;
    }

    // Count entries
    uint32_t offset = 0;
    int entry_count = 0;
    while (offset + sizeof(EFI_SIGNATURE_LIST) <= data_size) {
        EFI_SIGNATURE_LIST *sl = (EFI_SIGNATURE_LIST *)(data + offset);
        if (sl->SignatureListSize == 0) break;
        if (sl->SignatureSize > 0) {
            uint32_t payload = sl->SignatureListSize - sizeof(EFI_SIGNATURE_LIST) - sl->SignatureHeaderSize;
            entry_count += payload / sl->SignatureSize;
        }
        offset += sl->SignatureListSize;
    }

    // Header line
    {
        char line[60];
        int p = 0;
        line[p++] = ' '; line[p++] = ' ';
        const char *n = db_name;
        while (*n && p < 20) line[p++] = *n++;
        my_strcpy(line + p, ": ");
        p = my_strlen(line);
        fmt_num(line + p, entry_count);
        p = my_strlen(line);
        my_strcpy(line + p, " entries");
        sb_add_line(line, COL_BLACK);
    }

    // Detail each entry
    offset = 0;
    int idx = 0;
    while (offset + sizeof(EFI_SIGNATURE_LIST) <= data_size && idx < 8) {
        EFI_SIGNATURE_LIST *sl = (EFI_SIGNATURE_LIST *)(data + offset);
        if (sl->SignatureListSize == 0) break;
        const char *tname = sig_type_name(&sl->SignatureType);

        uint32_t hdr_end = sizeof(EFI_SIGNATURE_LIST) + sl->SignatureHeaderSize;
        uint32_t remaining = sl->SignatureListSize - hdr_end;
        uint32_t sig_off = 0;
        while (sig_off + sl->SignatureSize <= remaining && idx < 8) {
            uint8_t *sig_data = data + offset + hdr_end + sig_off + sizeof(EFI_SIGNATURE_DATA);
            uint32_t sig_data_len = sl->SignatureSize - sizeof(EFI_SIGNATURE_DATA);

            char line[60];
            int p = 0;
            line[p++] = ' '; line[p++] = ' '; line[p++] = ' '; line[p++] = ' ';
            const char *t = tname;
            while (*t && p < 16) line[p++] = *t++;
            line[p++] = ' ';

            EFI_GUID x509 = EFI_CERT_X509_GUID;
            if (guid_eq(&sl->SignatureType, &x509)) {
                char cn[40];
                extract_cn(sig_data, sig_data_len, cn, 40);
                const char *c = cn;
                while (*c && p < 58) line[p++] = *c++;
            } else {
                // Show first 8 bytes of hash as hex
                const char *h = "0123456789ABCDEF";
                int show = sig_data_len < 8 ? (int)sig_data_len : 8;
                for (int b = 0; b < show && p < 56; b++) {
                    line[p++] = h[(sig_data[b] >> 4) & 0xF];
                    line[p++] = h[sig_data[b] & 0xF];
                }
                if (sig_data_len > 8 && p < 58) { line[p++] = '.'; line[p++] = '.'; }
            }
            line[p] = 0;
            sb_add_line(line, COL_DKGRAY);

            sig_off += sl->SignatureSize;
            idx++;
        }

        offset += sl->SignatureListSize;
    }
}

static void load_secboot(void) {
    SecBootLineCount = 0;

    EFI_GUID glob = EFI_GLOBAL_VARIABLE_GUID;
    EFI_GUID secdb = EFI_IMAGE_SECURITY_DATABASE_GUID;

    // SecureBoot variable
    {
        uint8_t val = 0;
        UINTN sz = sizeof(val);
        EFI_STATUS st = ST->RuntimeServices->GetVariable(u"SecureBoot", &glob, NULL, &sz, &val);
        if (st == EFI_SUCCESS) {
            sb_add_line(val ? "Secure Boot: ENABLED" : "Secure Boot: DISABLED",
                        val ? 0x00008000 : COL_RED);
        } else {
            sb_add_line("Secure Boot: N/A", COL_DKGRAY);
        }
    }

    // SetupMode variable
    {
        uint8_t val = 0;
        UINTN sz = sizeof(val);
        EFI_STATUS st = ST->RuntimeServices->GetVariable(u"SetupMode", &glob, NULL, &sz, &val);
        if (st == EFI_SUCCESS) {
            sb_add_line(val ? "Mode: Setup (no PK enrolled)" : "Mode: User",
                        val ? 0x00CC8800 : COL_BLACK);
        } else {
            sb_add_line("Mode: N/A", COL_DKGRAY);
        }
    }

    sb_add_line("", COL_BLACK);
    sb_add_line("Key Databases:", COL_BLACK);

    // PK and KEK use global GUID; db and dbx use security db GUID
    parse_sig_db("PK (Platform Key)", u"PK", &glob);
    parse_sig_db("KEK (Key Exchange)", u"KEK", &glob);
    parse_sig_db("db (Allowed)", u"db", &secdb);
    parse_sig_db("dbx (Forbidden)", u"dbx", &secdb);
}

static void draw_secboot_content(Window *w) {
    int cx = w->x + BORDER + 6;
    int cy = w->y + TITLE_H + BORDER + 4;
    int lh = FONT_H + 3;
    int body_w = w->w - BORDER * 2 - 12;
    int body_h = w->h - TITLE_H - BORDER * 2 - 8;

    draw_sunken(cx - 2, cy - 2, body_w + 4, body_h + 4);

    int visible = (body_h - 4) / lh;
    int start = w->scroll_top;
    if (start < 0) start = 0;

    for (int i = start; i < SecBootLineCount && (i - start) < visible; i++) {
        int yy = cy + (i - start) * lh;
        uint32_t bg = (i == w->selected) ? COL_TITLE_ACT : COL_WHITE;
        uint32_t fg = (i == w->selected) ? COL_WHITE : SecBootLines[i].color;
        fill_rect(cx, yy, body_w, FONT_H + 1, bg);
        draw_text(cx + 2, yy, SecBootLines[i].text, fg, COL_TRANSPARENT);
    }
}

// ============================================================
// Boot Linux — scan partitions for kernels, boot directly
// ============================================================
#define MAX_KERNELS 16
static struct {
    char     path[80];       // display path like "Disk0:/EFI/ubuntu/vmlinuz.efi"
    CHAR16   wpath[80];      // UEFI path for Open()
    EFI_HANDLE vol_handle;   // which volume this is on
    int      vol_index;      // volume number for display
} FoundKernels[MAX_KERNELS];
static int KernelCount = 0;

// Kernel command line (editable by user)
static char KernelCmdline[256] = "initrd=\\initramfs-virt modules=loop,squashfs modloop=\\modloop-virt console=tty0 console=ttyS0 console=ttyS1";
static int  CmdlineLen = 108;
static int  CmdlineCursor = 108;
static int  BootLinuxSelected = 0;
static bool CmdlineEditing = false;

// Kernel filenames to search for
static const CHAR16 *kernel_names[] = {
    u"vmlinuz-virt", u"vmlinuz.efi", u"vmlinuz", u"bzImage", u"linux.efi",
    u"vmlinuz-linux", u"vmlinuz-lts", u"bzImage.efi", NULL
};

// Directories to search
static const CHAR16 *search_dirs[] = {
    u"\\", u"\\EFI\\", u"\\EFI\\BOOT\\", u"\\EFI\\ubuntu\\", u"\\EFI\\fedora\\",
    u"\\EFI\\centos\\", u"\\EFI\\debian\\", u"\\EFI\\arch\\", u"\\EFI\\Linux\\",
    u"\\boot\\", NULL
};

static void scan_volume_for_kernels(EFI_HANDLE vol_handle, int vol_idx) {
    EFI_GUID fs_guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs;
    if (BS->HandleProtocol(vol_handle, &fs_guid, (void**)&fs) != EFI_SUCCESS) return;

    EFI_FILE_PROTOCOL *root;
    if (fs->OpenVolume(fs, &root) != EFI_SUCCESS) return;

    for (int d = 0; search_dirs[d] && KernelCount < MAX_KERNELS; d++) {
        EFI_FILE_PROTOCOL *dir;
        if (root->Open(root, &dir, (CHAR16*)search_dirs[d], EFI_FILE_MODE_READ, 0) != EFI_SUCCESS)
            continue;

        for (int k = 0; kernel_names[k] && KernelCount < MAX_KERNELS; k++) {
            EFI_FILE_PROTOCOL *file;
            if (dir->Open(dir, &file, (CHAR16*)kernel_names[k], EFI_FILE_MODE_READ, 0) == EFI_SUCCESS) {
                file->Close(file);

                // Build display path
                char *p = FoundKernels[KernelCount].path;
                p[0] = 'V'; p[1] = 'o'; p[2] = 'l';
                p[3] = '0' + vol_idx;
                p[4] = ':';
                int pi = 5;
                // Copy dir
                const CHAR16 *dp = search_dirs[d];
                while (*dp && pi < 70) p[pi++] = (char)(*dp++ & 0x7F);
                // Copy filename
                const CHAR16 *fn = kernel_names[k];
                while (*fn && pi < 79) p[pi++] = (char)(*fn++ & 0x7F);
                p[pi] = 0;

                // Build UEFI path for opening
                CHAR16 *wp = FoundKernels[KernelCount].wpath;
                int wi = 0;
                dp = search_dirs[d];
                while (*dp && wi < 70) wp[wi++] = *dp++;
                fn = kernel_names[k];
                while (*fn && wi < 79) wp[wi++] = *fn++;
                wp[wi] = 0;

                FoundKernels[KernelCount].vol_handle = vol_handle;
                FoundKernels[KernelCount].vol_index = vol_idx;
                KernelCount++;
            }
        }
        dir->Close(dir);
    }
    root->Close(root);
}

static void scan_for_kernels(void) {
    KernelCount = 0;
    EFI_GUID fs_guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    UINTN handle_count = 0;
    EFI_HANDLE *handles = NULL;

    if (BS->LocateHandleBuffer(2, &fs_guid, NULL, &handle_count, &handles) != EFI_SUCCESS)
        return;

    for (UINTN i = 0; i < handle_count && KernelCount < MAX_KERNELS; i++) {
        scan_volume_for_kernels(handles[i], (int)i);
    }
    if (handles) BS->FreePool(handles);
}

// ---- LOAD_FILE2 for initrd ----
static uint8_t *InitrdData = NULL;
static UINTN    InitrdSize = 0;

static EFI_STATUS EFIAPI initrd_load_file(
    EFI_LOAD_FILE2_PROTOCOL *This __attribute__((unused)),
    EFI_DEVICE_PATH *FilePath __attribute__((unused)),
    bool BootPolicy __attribute__((unused)),
    UINTN *BufferSize,
    void *Buffer
) {
    if (!InitrdData || InitrdSize == 0) return 0x8000000000000005ULL; // NOT_FOUND
    if (!Buffer || *BufferSize < InitrdSize) {
        *BufferSize = InitrdSize;
        return EFI_BUFFER_TOO_SMALL;
    }
    my_memcpy(Buffer, InitrdData, InitrdSize);
    *BufferSize = InitrdSize;
    return EFI_SUCCESS;
}

static EFI_LOAD_FILE2_PROTOCOL InitrdProto = { initrd_load_file };

// Initrd device path: vendor media node with LINUX_EFI_INITRD_MEDIA_GUID + end node
static struct {
    // Vendor media device path node
    uint8_t v_type;      // 0x04 = Media
    uint8_t v_subtype;   // 0x03 = Vendor
    uint8_t v_len[2];    // 20 (4 header + 16 GUID)
    EFI_GUID v_guid;
    // End device path node
    uint8_t e_type;      // 0x7F = End
    uint8_t e_subtype;   // 0xFF = End Entire
    uint8_t e_len[2];    // 4
} __attribute__((packed)) InitrdDevPath = {
    0x04, 0x03, { 20, 0 }, LINUX_EFI_INITRD_MEDIA_GUID,
    0x7F, 0xFF, { 4, 0 }
};

static EFI_HANDLE InitrdHandle = NULL;

static void register_initrd(uint8_t *data, UINTN size) {
    InitrdData = data;
    InitrdSize = size;
    EFI_GUID lf2_guid = EFI_LOAD_FILE2_PROTOCOL_GUID;
    EFI_GUID dp_guid = EFI_DEVICE_PATH_PROTOCOL_GUID;
    InitrdHandle = NULL;
    // Install device path
    BS->InstallProtocolInterface(&InitrdHandle, &dp_guid, 0, &InitrdDevPath);
    // Install LOAD_FILE2 on the same handle
    BS->InstallProtocolInterface(&InitrdHandle, &lf2_guid, 0, &InitrdProto);
}

// Boot a kernel by filename (callable from terminal or autoboot)
static void boot_by_name(const char *kernel_name) {
    // Convert to CHAR16
    CHAR16 wkern[80];
    int k = 0;
    while (kernel_name[k] && k < 79) { wkern[k] = (CHAR16)kernel_name[k]; k++; }
    wkern[k] = 0;

    // Open kernel file
    EFI_FILE_PROTOCOL *file;
    if (RootDir->Open(RootDir, &file, wkern, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) return;

    // Read kernel into dynamically allocated buffer
    #define BOOT_KERN_MAX (32 * 1024 * 1024)
    uint64_t kp = 0;
    if (BS->AllocatePages(0, 2, BOOT_KERN_MAX / 4096, &kp) != EFI_SUCCESS) { file->Close(file); return; }
    uint8_t *kbuf = (uint8_t*)(uintptr_t)kp;
    UINTN ktotal = 0;
    while (ktotal < BOOT_KERN_MAX) {
        UINTN chunk = BOOT_KERN_MAX - ktotal;
        if (file->Read(file, &chunk, kbuf + ktotal) != EFI_SUCCESS || chunk == 0) break;
        ktotal += chunk;
    }
    file->Close(file);
    if (ktotal == 0) return;

    // Search for initrd
    #define BOOT_INITRD_MAX (64 * 1024 * 1024)
    uint64_t ip = 0;
    if (BS->AllocatePages(0, 2, BOOT_INITRD_MAX / 4096, &ip) != EFI_SUCCESS) return;
    uint8_t *ibuf = (uint8_t*)(uintptr_t)ip;
    UINTN itotal = 0;
    const CHAR16 *inames[] = { u"initramfs-virt", u"initramfs.img", u"initrd.img", u"initramfs-lts", u"initrd", NULL };
    for (int n = 0; inames[n] && itotal == 0; n++) {
        EFI_FILE_PROTOCOL *ifile;
        if (RootDir->Open(RootDir, &ifile, (CHAR16*)inames[n], EFI_FILE_MODE_READ, 0) == EFI_SUCCESS) {
            while (itotal < BOOT_INITRD_MAX) {
                UINTN chunk = BOOT_INITRD_MAX - itotal;
                if (ifile->Read(ifile, &chunk, ibuf + itotal) != EFI_SUCCESS || chunk == 0) break;
                itotal += chunk;
            }
            ifile->Close(ifile);
        }
    }

    // Build command line
    char cmdline[256];
    int cl = 0;
    const char *def = "modules=loop,squashfs console=tty0 console=ttyS0 console=ttyS1";
    while (*def && cl < 255) cmdline[cl++] = *def++;
    cmdline[cl] = 0;

    ST->ConOut->ClearScreen(ST->ConOut);
    print(u"dEFIant: Direct boot\r\n");

    direct_boot_linux(kbuf, ktotal, itotal > 0 ? ibuf : NULL, itotal, cmdline, SelfImage, ST);

    // Fallback to EFI stub
    print(u"Direct boot failed, trying EFI stub...\r\n");
    EFI_HANDLE child = NULL;
    if (BS->LoadImage(0, SelfImage, NULL, kbuf, ktotal, &child) == EFI_SUCCESS) {
        BS->StartImage(child, NULL, NULL);
    }
    print(u"Boot FAILED.\r\n");
}

static void boot_kernel(int idx) {
    if (idx < 0 || idx >= KernelCount) return;

    // Open the volume
    EFI_GUID fs_guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs;
    if (BS->HandleProtocol(FoundKernels[idx].vol_handle, &fs_guid, (void**)&fs) != EFI_SUCCESS) return;

    EFI_FILE_PROTOCOL *root;
    if (fs->OpenVolume(fs, &root) != EFI_SUCCESS) return;

    // Read kernel into memory
    EFI_FILE_PROTOCOL *file;
    if (root->Open(root, &file, FoundKernels[idx].wpath, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) {
        root->Close(root);
        return;
    }
    // Allocate kernel buffer dynamically (32MB)
    #define KERNEL_MAX (32 * 1024 * 1024)
    uint64_t kernel_phys = 0;
    if (BS->AllocatePages(0, 2, KERNEL_MAX / 4096, &kernel_phys) != EFI_SUCCESS) {
        file->Close(file); root->Close(root); return;
    }
    uint8_t *kernel_buf = (uint8_t*)(uintptr_t)kernel_phys;
    UINTN total = 0;
    while (total < KERNEL_MAX) {
        UINTN chunk = KERNEL_MAX - total;
        if (file->Read(file, &chunk, kernel_buf + total) != EFI_SUCCESS || chunk == 0) break;
        total += chunk;
    }
    file->Close(file);

    if (total == 0) { root->Close(root); return; }

    // Allocate initrd buffer dynamically (64MB)
    #define INITRD_MAX (64 * 1024 * 1024)
    uint64_t initrd_phys = 0;
    if (BS->AllocatePages(0, 2, INITRD_MAX / 4096, &initrd_phys) != EFI_SUCCESS) {
        root->Close(root); return;
    }
    uint8_t *initrd_buf = (uint8_t*)(uintptr_t)initrd_phys;
    UINTN initrd_total = 0;
    // Try common initrd names
    const CHAR16 *initrd_names[] = {
        u"initramfs.img", u"initrd.img", u"initramfs-lts", u"initrd",
        u"initramfs-linux.img", NULL
    };
    // Search same directory as kernel, then root
    for (int n = 0; initrd_names[n] && initrd_total == 0; n++) {
        EFI_FILE_PROTOCOL *ifile;
        // Try root of volume
        if (root->Open(root, &ifile, (CHAR16*)initrd_names[n], EFI_FILE_MODE_READ, 0) == EFI_SUCCESS) {
            while (initrd_total < INITRD_MAX) {
                UINTN chunk = INITRD_MAX - initrd_total;
                if (ifile->Read(ifile, &chunk, initrd_buf + initrd_total) != EFI_SUCCESS || chunk == 0) break;
                initrd_total += chunk;
            }
            ifile->Close(ifile);
        }
    }
    root->Close(root);

    // Register initrd via LOAD_FILE2 if found
    if (initrd_total > 0) {
        register_initrd(initrd_buf, initrd_total);
    }

    // Load kernel image from buffer
    EFI_HANDLE child = NULL;
    EFI_STATUS st = BS->LoadImage(0, SelfImage, NULL, kernel_buf, total, &child);
    if (st != EFI_SUCCESS) return;

    // Set command line and device handle
    {
        EFI_GUID lip_guid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
        EFI_LOADED_IMAGE_PROTOCOL *li;
        if (BS->HandleProtocol(child, &lip_guid, (void**)&li) == EFI_SUCCESS) {
            li->DeviceHandle = FoundKernels[idx].vol_handle;
            if (CmdlineLen > 0) {
                static CHAR16 wcmdline[256];
                for (int i = 0; i < CmdlineLen && i < 255; i++)
                    wcmdline[i] = (CHAR16)KernelCmdline[i];
                wcmdline[CmdlineLen] = 0;
                li->LoadOptions = wcmdline;
                li->LoadOptionsSize = (CmdlineLen + 1) * 2;
            }
        }
    }

    // If ramdisk exists, append its address to the kernel command line
    // so Linux can find it via memmap= and /dev/mem
    if (RamdiskCreated && RamdiskAddr && CmdlineLen < 200) {
        // Append " defiant_rd=<hex_addr>,<hex_size>"
        char *p = KernelCmdline + CmdlineLen;
        *p++ = ' ';
        const char *tag = "defiant_rd=0x";
        while (*tag) *p++ = *tag++;
        // Write hex address
        const char *hex = "0123456789abcdef";
        uint64_t a = RamdiskAddr;
        // Find first non-zero nibble
        int shift = 60;
        while (shift > 0 && ((a >> shift) & 0xF) == 0) shift -= 4;
        for (int s = shift; s >= 0; s -= 4) *p++ = hex[(a >> s) & 0xF];
        *p++ = ','; *p++ = '0'; *p++ = 'x';
        uint64_t sz = RamdiskSize;
        shift = 60;
        while (shift > 0 && ((sz >> shift) & 0xF) == 0) shift -= 4;
        for (int s = shift; s >= 0; s -= 4) *p++ = hex[(sz >> s) & 0xF];
        *p = 0;
        CmdlineLen = (int)(p - KernelCmdline);
    }

    // Clear screen and show boot status
    ST->ConOut->ClearScreen(ST->ConOut);
    print(u"dEFIant: Booting kernel...\r\n");
    CHAR16 msg[80] = u"  Kernel: ";
    int mp = 10;
    const char *kp = FoundKernels[idx].path;
    while (*kp && mp < 78) { msg[mp++] = (CHAR16)*kp++; }
    msg[mp] = 0;
    print(msg);
    print(u"\r\n");
    if (initrd_total > 0) {
        print(u"  Initrd: loaded via LOAD_FILE2\r\n");
    } else {
        print(u"  Initrd: none found\r\n");
    }
    print(u"  Cmdline: ");
    CHAR16 cmsg[260];
    for (int i = 0; i < CmdlineLen && i < 258; i++) cmsg[i] = (CHAR16)KernelCmdline[i];
    cmsg[CmdlineLen] = 0;
    print(cmsg);
    print(u"\r\n\r\nStarting...\r\n");

    // Use direct Linux boot protocol (bypasses EFI stub)
    // This gives us full control over initrd, E820 map, etc.
    // and is the foundation for the hypervisor later.
    ST->ConOut->ClearScreen(ST->ConOut);
    print(u"dEFIant: Direct boot via Linux protocol\r\n");

    // Build command line as char*
    char cmdline_char[256];
    for (int i = 0; i < CmdlineLen && i < 255; i++)
        cmdline_char[i] = KernelCmdline[i];
    cmdline_char[CmdlineLen] = 0;

    direct_boot_linux(
        kernel_buf, total,
        initrd_total > 0 ? initrd_buf : NULL, initrd_total,
        cmdline_char,
        SelfImage, ST
    );

    // If we get here, direct boot failed — try EFI stub fallback
    print(u"Direct boot failed, trying EFI stub...\r\n");
    {
        EFI_HANDLE child = NULL;
        EFI_STATUS st2 = BS->LoadImage(0, SelfImage, NULL, kernel_buf, total, &child);
        if (st2 == EFI_SUCCESS) {
            EFI_GUID lip_guid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
            EFI_LOADED_IMAGE_PROTOCOL *li;
            if (BS->HandleProtocol(child, &lip_guid, (void**)&li) == EFI_SUCCESS) {
                li->DeviceHandle = FoundKernels[idx].vol_handle;
                if (CmdlineLen > 0) {
                    static CHAR16 wcmdline[256];
                    for (int i = 0; i < CmdlineLen && i < 255; i++)
                        wcmdline[i] = (CHAR16)KernelCmdline[i];
                    wcmdline[CmdlineLen] = 0;
                    li->LoadOptions = wcmdline;
                    li->LoadOptionsSize = (CmdlineLen + 1) * 2;
                }
            }
            BS->StartImage(child, NULL, NULL);
        }
    }

    print(u"\r\nBoot FAILED. Press any key.\r\n");
    EFI_INPUT_KEY k;
    while (ST->ConIn->ReadKeyStroke(ST->ConIn, &k) != EFI_SUCCESS) stall(10000);
    need_redraw = true;
}

static void draw_bootlinux_content(Window *w) {
    int cx = w->x + BORDER + 6;
    int cy = w->y + TITLE_H + BORDER + 4;
    int lh = FONT_H + 3;
    int body_w = w->w - BORDER * 2 - 12;

    // Title
    draw_text(cx, cy, "Found Kernels:", COL_BLACK, COL_TRANSPARENT);
    cy += lh + 2;

    if (KernelCount == 0) {
        draw_text(cx, cy, "No bootable kernels found.", COL_RED, COL_TRANSPARENT);
        draw_text(cx, cy + lh * 2, "Searched for vmlinuz.efi, vmlinuz,", COL_DKGRAY, COL_TRANSPARENT);
        draw_text(cx, cy + lh * 3, "bzImage in EFI/*/  and /boot/", COL_DKGRAY, COL_TRANSPARENT);
        return;
    }

    // Kernel list
    draw_sunken(cx - 2, cy - 2, body_w + 4, (KernelCount > 8 ? 8 : KernelCount) * lh + 4);
    for (int i = 0; i < KernelCount && i < 8; i++) {
        int yy = cy + i * lh;
        uint32_t bg = (i == BootLinuxSelected) ? COL_TITLE_ACT : COL_WHITE;
        uint32_t fg = (i == BootLinuxSelected) ? COL_WHITE : COL_BLACK;
        fill_rect(cx, yy, body_w, FONT_H + 2, bg);
        draw_text(cx + 2, yy + 1, FoundKernels[i].path, fg, COL_TRANSPARENT);
    }
    cy += (KernelCount > 8 ? 8 : KernelCount) * lh + 8;

    // Command line editor
    draw_text(cx, cy, "Kernel command line:", COL_BLACK, COL_TRANSPARENT);
    cy += lh;
    draw_sunken(cx - 2, cy - 2, body_w + 4, FONT_H + 8);
    fill_rect(cx, cy, body_w, FONT_H + 4, COL_WHITE);
    draw_text(cx + 2, cy + 2, KernelCmdline,
              CmdlineEditing ? COL_BLACK : COL_DKGRAY, COL_TRANSPARENT);
    if (CmdlineEditing) {
        // Draw cursor
        int cursor_x = cx + 2 + CmdlineCursor * FONT_W;
        fill_rect(cursor_x, cy + 1, 1, FONT_H + 2, COL_BLACK);
    }
    cy += FONT_H + 12;

    // Buttons
    if (!CmdlineEditing) {
        draw_raised(cx, cy, 80, 20);
        draw_text(cx + 12, cy + 5, "  Boot  ", COL_BLACK, COL_TRANSPARENT);

        draw_raised(cx + 90, cy, 80, 20);
        draw_text(cx + 98, cy + 5, "Edit Cmd", COL_BLACK, COL_TRANSPARENT);

        draw_raised(cx + 180, cy, 80, 20);
        draw_text(cx + 192, cy + 5, "Rescan", COL_BLACK, COL_TRANSPARENT);
    } else {
        draw_raised(cx, cy, 80, 20);
        draw_text(cx + 16, cy + 5, " Done ", COL_BLACK, COL_TRANSPARENT);
    }
}

// ============================================================
// Text Editor
// ============================================================
#define ED_MAX_SIZE (64 * 1024)  // 64KB max file
#define ED_MAX_LINES 2000

static struct {
    char buf[ED_MAX_SIZE];      // file content
    int  len;                   // total bytes
    int  cx, cy;                // cursor col, row (in file)
    int  scroll_y;              // first visible line
    int  line_starts[ED_MAX_LINES]; // byte offset of each line start
    int  line_count;
    char filename[80];          // current filename
    CHAR16 wfilename[80];       // CHAR16 version
    bool modified;
    bool active;
} Editor;

static void ed_reindex(void) {
    // Build line_starts[] from buf
    Editor.line_count = 0;
    Editor.line_starts[0] = 0;
    Editor.line_count = 1;
    for (int i = 0; i < Editor.len && Editor.line_count < ED_MAX_LINES; i++) {
        if (Editor.buf[i] == '\n') {
            Editor.line_starts[Editor.line_count++] = i + 1;
        }
    }
}

static int ed_line_len(int line) {
    if (line < 0 || line >= Editor.line_count) return 0;
    int start = Editor.line_starts[line];
    int end;
    if (line + 1 < Editor.line_count)
        end = Editor.line_starts[line + 1];
    else
        end = Editor.len;
    // Exclude trailing \n or \r\n
    if (end > start && Editor.buf[end - 1] == '\n') end--;
    if (end > start && Editor.buf[end - 1] == '\r') end--;
    return end - start;
}

static void ed_open(const char *fname) {
    // Copy filename
    my_strcpy(Editor.filename, fname);
    int k = 0;
    while (fname[k] && k < 79) { Editor.wfilename[k] = (CHAR16)fname[k]; k++; }
    Editor.wfilename[k] = 0;

    // Read file
    Editor.len = 0;
    Editor.cx = 0; Editor.cy = 0; Editor.scroll_y = 0;
    Editor.modified = false;
    Editor.active = true;

    EFI_FILE_PROTOCOL *file;
    if (RootDir->Open(RootDir, &file, Editor.wfilename, EFI_FILE_MODE_READ, 0) == EFI_SUCCESS) {
        UINTN rsize = ED_MAX_SIZE - 1;
        file->Read(file, &rsize, Editor.buf);
        Editor.len = (int)rsize;
        file->Close(file);
    }
    Editor.buf[Editor.len] = 0;

    // Strip \r from \r\n for simpler editing
    int w = 0;
    for (int r = 0; r < Editor.len; r++) {
        if (Editor.buf[r] != '\r')
            Editor.buf[w++] = Editor.buf[r];
    }
    Editor.len = w;
    Editor.buf[Editor.len] = 0;

    ed_reindex();
}

static void ed_save(void) {
    // Convert \n back to \r\n for UEFI filesystem
    static char save_buf[ED_MAX_SIZE + ED_MAX_LINES];
    int w = 0;
    for (int r = 0; r < Editor.len && w < ED_MAX_SIZE + ED_MAX_LINES - 2; r++) {
        if (Editor.buf[r] == '\n') {
            save_buf[w++] = '\r';
            save_buf[w++] = '\n';
        } else {
            save_buf[w++] = Editor.buf[r];
        }
    }

    // Delete old file, create new
    EFI_FILE_PROTOCOL *file;
    // Try to open and delete existing
    if (RootDir->Open(RootDir, &file, Editor.wfilename, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0) == EFI_SUCCESS) {
        file->Delete(file);
    }
    // Create new
    if (RootDir->Open(RootDir, &file, Editor.wfilename,
                      EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0) == EFI_SUCCESS) {
        UINTN wsize = (UINTN)w;
        file->Write(file, &wsize, save_buf);
        file->Close(file);
        Editor.modified = false;
    }
}

static void ed_insert_char(char c) {
    if (Editor.len >= ED_MAX_SIZE - 1) return;
    int pos = Editor.line_starts[Editor.cy] + Editor.cx;
    if (pos > Editor.len) pos = Editor.len;
    // Shift right
    my_memmove(Editor.buf + pos + 1, Editor.buf + pos, Editor.len - pos);
    Editor.buf[pos] = c;
    Editor.len++;
    Editor.buf[Editor.len] = 0;
    if (c == '\n') {
        Editor.cy++;
        Editor.cx = 0;
    } else {
        Editor.cx++;
    }
    Editor.modified = true;
    ed_reindex();
}

static void ed_delete_char(void) {
    // Backspace: delete char before cursor
    int pos = Editor.line_starts[Editor.cy] + Editor.cx;
    if (pos <= 0) return;
    pos--;
    char deleted = Editor.buf[pos];
    my_memmove(Editor.buf + pos, Editor.buf + pos + 1, Editor.len - pos - 1);
    Editor.len--;
    Editor.buf[Editor.len] = 0;
    if (deleted == '\n') {
        Editor.cy--;
        Editor.cx = ed_line_len(Editor.cy);
    } else {
        Editor.cx--;
    }
    if (Editor.cx < 0) Editor.cx = 0;
    Editor.modified = true;
    ed_reindex();
}

static void ed_handle_key(EFI_INPUT_KEY *key) {
    // Ctrl+S = save (Ctrl+S sends UnicodeChar 19)
    if (key->UnicodeChar == 19) { // Ctrl+S
        ed_save();
        return;
    }

    // Arrow keys
    if (key->ScanCode == 1) { // Up
        if (Editor.cy > 0) {
            Editor.cy--;
            int ll = ed_line_len(Editor.cy);
            if (Editor.cx > ll) Editor.cx = ll;
        }
    } else if (key->ScanCode == 2) { // Down
        if (Editor.cy < Editor.line_count - 1) {
            Editor.cy++;
            int ll = ed_line_len(Editor.cy);
            if (Editor.cx > ll) Editor.cx = ll;
        }
    } else if (key->ScanCode == 3) { // Left
        if (Editor.cx > 0) Editor.cx--;
        else if (Editor.cy > 0) { Editor.cy--; Editor.cx = ed_line_len(Editor.cy); }
    } else if (key->ScanCode == 4) { // Right
        if (Editor.cx < ed_line_len(Editor.cy)) Editor.cx++;
        else if (Editor.cy < Editor.line_count - 1) { Editor.cy++; Editor.cx = 0; }
    } else if (key->ScanCode == 5) { // Home
        Editor.cx = 0;
    } else if (key->ScanCode == 6) { // End
        Editor.cx = ed_line_len(Editor.cy);
    } else if (key->ScanCode == 9) { // Page Up
        Editor.cy -= 20;
        if (Editor.cy < 0) Editor.cy = 0;
        int ll = ed_line_len(Editor.cy);
        if (Editor.cx > ll) Editor.cx = ll;
    } else if (key->ScanCode == 10) { // Page Down
        Editor.cy += 20;
        if (Editor.cy >= Editor.line_count) Editor.cy = Editor.line_count - 1;
        int ll = ed_line_len(Editor.cy);
        if (Editor.cx > ll) Editor.cx = ll;
    } else if (key->ScanCode == 8) { // Delete
        int pos = Editor.line_starts[Editor.cy] + Editor.cx;
        if (pos < Editor.len) {
            my_memmove(Editor.buf + pos, Editor.buf + pos + 1, Editor.len - pos - 1);
            Editor.len--;
            Editor.buf[Editor.len] = 0;
            Editor.modified = true;
            ed_reindex();
        }
    } else if (key->UnicodeChar == 8) { // Backspace
        ed_delete_char();
    } else if (key->UnicodeChar == 13) { // Enter
        ed_insert_char('\n');
    } else if (key->UnicodeChar == 9) { // Tab -> 4 spaces
        for (int s = 0; s < 4; s++) ed_insert_char(' ');
    } else if (key->UnicodeChar >= 32 && key->UnicodeChar < 127) {
        ed_insert_char((char)key->UnicodeChar);
    }

    // Keep cursor visible (scroll)
    if (Editor.cy < Editor.scroll_y) Editor.scroll_y = Editor.cy;
    // visible_lines depends on window size, approximate
    int vis = 25;
    if (Editor.cy >= Editor.scroll_y + vis) Editor.scroll_y = Editor.cy - vis + 1;
}

static void draw_editor_content(Window *w) {
    if (!Editor.active) return;

    int cx = w->x + BORDER;
    int cy = w->y + TITLE_H + BORDER;
    int cw = w->w - BORDER * 2;
    int ch = w->h - TITLE_H - BORDER * 2;

    // Status bar at top (filename, line/col, modified, save hint)
    fill_rect(cx, cy, cw, FONT_H + 4, COL_LTGRAY);
    draw_text(cx + 4, cy + 2, Editor.filename, COL_BLACK, COL_TRANSPARENT);

    char status[40];
    int p = 0;
    // Line number
    status[p++] = ' '; status[p++] = 'L';
    char tmp[8]; fmt_num(tmp, Editor.cy + 1);
    for (int i = 0; tmp[i]; i++) status[p++] = tmp[i];
    status[p++] = ':'; status[p++] = 'C';
    fmt_num(tmp, Editor.cx + 1);
    for (int i = 0; tmp[i]; i++) status[p++] = tmp[i];
    if (Editor.modified) { status[p++] = ' '; status[p++] = '*'; }
    status[p] = 0;
    draw_text(cx + cw - p * FONT_W - 4, cy + 2, status, COL_BLACK, COL_TRANSPARENT);

    // Help hint
    int hint_y = cy + ch - FONT_H - 3;
    fill_rect(cx, hint_y, cw, FONT_H + 3, COL_LTGRAY);
    draw_text(cx + 4, hint_y + 1, "Ctrl+S:Save  Esc:Close  PgUp/PgDn:Scroll", COL_DKGRAY, COL_TRANSPARENT);

    // Text area
    int text_y = cy + FONT_H + 5;
    int text_h = hint_y - text_y - 1;
    draw_sunken(cx, text_y - 1, cw, text_h + 2);
    fill_rect(cx + 2, text_y, cw - 4, text_h, COL_WHITE);

    int visible_lines = text_h / (FONT_H + 1);
    // Update scroll calculation for ed_handle_key
    int cols = (cw - 8 - 32) / FONT_W; // text area cols (minus line numbers)
    if (cols < 10) cols = 10;

    for (int i = 0; i < visible_lines && (Editor.scroll_y + i) < Editor.line_count; i++) {
        int line = Editor.scroll_y + i;
        int yy = text_y + i * (FONT_H + 1) + 1;

        // Line number (gray, right-aligned in 4-char gutter)
        char lnum[5];
        int ln = line + 1;
        lnum[0] = (ln >= 1000) ? '0' + (ln / 1000) % 10 : ' ';
        lnum[1] = (ln >= 100) ? '0' + (ln / 100) % 10 : ' ';
        lnum[2] = (ln >= 10) ? '0' + (ln / 10) % 10 : ' ';
        lnum[3] = '0' + ln % 10;
        lnum[4] = 0;
        draw_text(cx + 3, yy, lnum, COL_DKGRAY, COL_TRANSPARENT);

        // Line content
        int start = Editor.line_starts[line];
        int ll = ed_line_len(line);
        int tx = cx + 36; // after line numbers
        for (int j = 0; j < ll && j < cols; j++) {
            char c = Editor.buf[start + j];
            if (c < 32) c = '.';
            // Cursor highlight
            if (line == Editor.cy && j == Editor.cx) {
                fill_rect(tx + j * FONT_W, yy, FONT_W, FONT_H, COL_BLACK);
                draw_char(tx + j * FONT_W, yy, c, COL_WHITE, COL_TRANSPARENT);
            } else {
                draw_char(tx + j * FONT_W, yy, c, COL_BLACK, COL_TRANSPARENT);
            }
        }
        // Cursor at end of line
        if (line == Editor.cy && Editor.cx >= ll) {
            fill_rect(tx + ll * FONT_W, yy, FONT_W, FONT_H, COL_BLACK);
        }
    }
}

// ============================================================
// Window Drawing
// ============================================================
static void draw_window(Window *w) {
    if (!w->active || w->minimized) return;

    // Outer raised bevel
    draw_raised(w->x, w->y, w->w, w->h);

    // Title bar
    uint32_t title_col = (w == focused) ? COL_TITLE_ACT : COL_TITLE_INACT;
    fill_rect(w->x + BORDER, w->y + BORDER, w->w - BORDER * 2, TITLE_H - BORDER, title_col);

    // Title text
    draw_text(w->x + BORDER + 4, w->y + BORDER + 3, w->title, COL_WHITE, COL_TRANSPARENT);

    // Buttons on right side of title bar
    int btn_y = w->y + BORDER + 2;
    int btn_x_base = w->x + w->w - BORDER - 3;

    // Close button (X)
    int cx = btn_x_base - BTN_W;
    draw_raised(cx, btn_y, BTN_W, BTN_H);
    draw_char(cx + 4, btn_y + 3, 'x', COL_BLACK, COL_TRANSPARENT);

    // Maximize button
    int mx = cx - BTN_W - 1;
    draw_raised(mx, btn_y, BTN_W, BTN_H);
    // Draw small square outline for maximize
    hline(mx + 4, btn_y + 3, 8, COL_BLACK);
    hline(mx + 4, btn_y + 10, 8, COL_BLACK);
    vline(mx + 4, btn_y + 3, 8, COL_BLACK);
    vline(mx + 11, btn_y + 3, 8, COL_BLACK);

    // Minimize button
    int mnx = mx - BTN_W - 1;
    draw_raised(mnx, btn_y, BTN_W, BTN_H);
    hline(mnx + 4, btn_y + 10, 8, COL_BLACK); // underscore

    // Client area
    fill_rect(w->x + BORDER, w->y + TITLE_H, w->w - BORDER * 2, w->h - TITLE_H - BORDER, COL_WINDOW);

    // Draw content based on type
    switch (w->type) {
        case WIN_PROGMAN:  draw_progman_content(w); break;
        case WIN_TERMINAL: draw_terminal_content(w); break;
        case WIN_FILEMGR:  draw_filemgr_content(w); break;
        case WIN_CLOCK:    draw_clock_content(w); break;
        case WIN_ABOUT:    draw_about_content(w); break;
        case WIN_BOOTMGR: draw_bootmgr_content(w); break;
        case WIN_EFIVARS:  draw_efivars_content(w); break;
        case WIN_CPUINFO:  draw_cpuinfo_content(w); break;
        case WIN_MEMMAP:   draw_memmap_content(w); break;
        case WIN_DISKINFO: draw_diskinfo_content(w); break;
        case WIN_BOOTLINUX: draw_bootlinux_content(w); break;
        case WIN_EDITOR:    draw_editor_content(w); break;
        case WIN_USBINFO:   draw_usbinfo_content(w); break;
        case WIN_NETINFO:   draw_netinfo_content(w); break;
        case WIN_SECBOOT:   draw_secboot_content(w); break;
        default: break;
    }
}

// ============================================================
// Cursor save/restore/draw
// ============================================================
static void save_cursor(void) {
    for (int row = 0; row < 16; row++)
        for (int col = 0; col < 16; col++)
            CursorBackup[row * 16 + col] = get_pixel(MouseX + col, MouseY + row);
    OldMouseX = MouseX;
    OldMouseY = MouseY;
    CursorSaved = true;
}

static void restore_cursor(void) {
    if (!CursorSaved) return;
    for (int row = 0; row < 16; row++)
        for (int col = 0; col < 16; col++)
            put_pixel(OldMouseX + col, OldMouseY + row, CursorBackup[row * 16 + col]);
}

static bool cursor_bit(int row, int col) {
    if (row < 0 || row >= 16 || col < 0 || col >= 16) return false;
    return (CursorBitmap[row] >> (15 - col)) & 1;
}

static void draw_cursor(void) {
    for (int row = 0; row < 16; row++) {
        for (int col = 0; col < 16; col++) {
            if (cursor_bit(row, col)) {
                put_pixel(MouseX + col, MouseY + row, COL_WHITE);
            } else if (cursor_bit(row - 1, col) || cursor_bit(row + 1, col) ||
                       cursor_bit(row, col - 1) || cursor_bit(row, col + 1)) {
                put_pixel(MouseX + col, MouseY + row, COL_BLACK);
            }
        }
    }
}

// ============================================================
// Mouse — UEFI protocols first, i8042 fallback
// ============================================================

// Method tracking
static enum { MOUSE_NONE, MOUSE_SIMPLE, MOUSE_ABSOLUTE, MOUSE_I8042 } MouseMethod = MOUSE_NONE;

// UEFI protocol pointers (we store ALL handles and poll each)
#define MAX_POINTER_HANDLES 8
static EFI_SIMPLE_POINTER_PROTOCOL   *SimplePointers[MAX_POINTER_HANDLES];
static int                            SimplePointerCount = 0;
static EFI_ABSOLUTE_POINTER_PROTOCOL *AbsPointers[MAX_POINTER_HANDLES];
static int                            AbsPointerCount = 0;

typedef struct { int dx, dy; uint8_t buttons; } MousePacket;

static void clamp(int *v, int lo, int hi) { if (*v < lo) *v = lo; if (*v > hi) *v = hi; }

// i8042 helpers
static void i8042_wait_input(void)  { while (inb(0x64) & 0x02); }
static void i8042_wait_output(void) { while (!(inb(0x64) & 0x01)); }
static void i8042_flush(void) { while (inb(0x64) & 0x01) inb(0x60); }

static void mouse_init(void) {
    // Try 1: Enumerate all EFI_SIMPLE_POINTER_PROTOCOL handles
    {
        EFI_GUID guid = EFI_SIMPLE_POINTER_PROTOCOL_GUID;
        UINTN count = 0;
        EFI_HANDLE *handles = NULL;
        if (BS->LocateHandleBuffer(2, &guid, NULL, &count, &handles) == EFI_SUCCESS) {
            for (UINTN i = 0; i < count && SimplePointerCount < MAX_POINTER_HANDLES; i++) {
                EFI_SIMPLE_POINTER_PROTOCOL *sp;
                if (BS->HandleProtocol(handles[i], &guid, (void**)&sp) == EFI_SUCCESS) {
                    sp->Reset(sp, 0);
                    SimplePointers[SimplePointerCount++] = sp;
                }
            }
            BS->FreePool(handles);
        }
    }

    // Try 2: Enumerate all EFI_ABSOLUTE_POINTER_PROTOCOL handles
    {
        EFI_GUID guid = EFI_ABSOLUTE_POINTER_PROTOCOL_GUID;
        UINTN count = 0;
        EFI_HANDLE *handles = NULL;
        if (BS->LocateHandleBuffer(2, &guid, NULL, &count, &handles) == EFI_SUCCESS) {
            for (UINTN i = 0; i < count && AbsPointerCount < MAX_POINTER_HANDLES; i++) {
                EFI_ABSOLUTE_POINTER_PROTOCOL *ap;
                if (BS->HandleProtocol(handles[i], &guid, (void**)&ap) == EFI_SUCCESS) {
                    ap->Reset(ap, 0);
                    AbsPointers[AbsPointerCount++] = ap;
                }
            }
            BS->FreePool(handles);
        }
    }

    // Try 3: i8042 PS/2 — always enable the aux device and reporting,
    // but only touch the command byte if no UEFI protocols exist
    // (rewriting the command byte can break UEFI keyboard handling)
    if (SimplePointerCount == 0 && AbsPointerCount == 0) {
        i8042_wait_input();
        outb(0x64, 0x20); // read command byte
        i8042_wait_output();
        uint8_t cmd = inb(0x60);
        cmd &= ~0x02; // disable aux interrupt
        i8042_wait_input();
        outb(0x64, 0x60); // write command byte
        i8042_wait_input();
        outb(0x60, cmd);
    }
    // Always enable aux device and data reporting (safe, doesn't affect keyboard)
    i8042_wait_input();
    outb(0x64, 0xA8); // enable aux device
    i8042_wait_input();
    outb(0x64, 0xD4); // write to aux device
    i8042_wait_input();
    outb(0x60, 0xF4); // enable data reporting
    i8042_flush();

    MouseReady = true;
}

static bool mouse_poll(MousePacket *pkt) {
    if (!MouseReady) return false;
    pkt->dx = 0; pkt->dy = 0; pkt->buttons = 0;

    // Try UEFI Simple Pointer Protocol (all handles)
    for (int i = 0; i < SimplePointerCount; i++) {
        EFI_SIMPLE_POINTER_STATE state;
        if (SimplePointers[i]->GetState(SimplePointers[i], &state) == EFI_SUCCESS) {
            int dx = state.RelX, dy = state.RelY;
            // Scale by resolution if > 1
            if (SimplePointers[i]->Mode && SimplePointers[i]->Mode->ResX > 1)
                dx = dx / (int)SimplePointers[i]->Mode->ResX;
            if (SimplePointers[i]->Mode && SimplePointers[i]->Mode->ResY > 1)
                dy = dy / (int)SimplePointers[i]->Mode->ResY;
            pkt->dx += dx;
            pkt->dy += dy;
            if (state.LeftButton) pkt->buttons |= 1;
            if (state.RightButton) pkt->buttons |= 2;
            MouseMethod = MOUSE_SIMPLE;
            return true;
        }
    }

    // Try UEFI Absolute Pointer Protocol (all handles)
    for (int i = 0; i < AbsPointerCount; i++) {
        EFI_ABSOLUTE_POINTER_STATE state;
        if (AbsPointers[i]->GetState(AbsPointers[i], &state) == EFI_SUCCESS) {
            EFI_ABSOLUTE_POINTER_MODE *m = AbsPointers[i]->Mode;
            if (m && m->AbsoluteMaxX > m->AbsoluteMinX && m->AbsoluteMaxY > m->AbsoluteMinY) {
                int new_x = (int)((state.CurrentX - m->AbsoluteMinX) * SCREEN_W / (m->AbsoluteMaxX - m->AbsoluteMinX));
                int new_y = (int)((state.CurrentY - m->AbsoluteMinY) * SCREEN_H / (m->AbsoluteMaxY - m->AbsoluteMinY));
                clamp(&new_x, 0, SCREEN_W - 16);
                clamp(&new_y, 0, SCREEN_H - 16);
                pkt->dx = new_x - MouseX;
                pkt->dy = new_y - MouseY;
            }
            if (state.ActiveButtons & 1) pkt->buttons |= 1;
            MouseMethod = MOUSE_ABSOLUTE;
            return true;
        }
    }

    // Fallback: always try i8042 direct PS/2 as last resort
    // (init was only done if no UEFI protocols, but data may still arrive)
    {
        uint8_t status = inb(0x64);
        if ((status & 0x21) == 0x21) { // Both OBF and AUX bits set
            uint8_t b0 = inb(0x60);
            // Validate: bit 3 must be set in PS/2 mouse byte 0 (always-1 bit)
            if (b0 & 0x08) {
                i8042_wait_output();
                uint8_t b1 = inb(0x60);
                i8042_wait_output();
                uint8_t b2 = inb(0x60);
                pkt->buttons = b0 & 0x07;
                pkt->dx = (b0 & 0x10) ? ((int)b1 | (int)0xFFFFFF00) : b1;
                pkt->dy = (b0 & 0x20) ? ((int)b2 | (int)0xFFFFFF00) : b2;
                pkt->dy = -pkt->dy;
                MouseMethod = MOUSE_I8042;
                return true;
            }
            // Not a valid mouse packet — discard
        }
    }

    return false;
}

// ============================================================
// Window Manager
// ============================================================
static Window *create_window(WinType type, const char *title, int x, int y, int w, int h) {
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (!windows[i].active) {
            Window *win = &windows[i];
            my_memset(win, 0, sizeof(Window));
            win->active = true;
            win->minimized = false;
            win->type = type;
            win->x = x;
            win->y = y;
            win->w = w;
            win->h = h;
            win->z = next_z++;
            my_strcpy(win->title, title);
            // Initialize terminal text to spaces
            if (type == WIN_TERMINAL) {
                my_memset(win->text, ' ', 80 * 25);
                win->text_len = 0;
                win->cursor_col = 0;
                win->cursor_row = 0;
                win->cmd_len = 0;
            }
            return win;
        }
    }
    return NULL;
}

static void close_window(Window *w) {
    w->active = false;
    if (focused == w) focused = NULL;
    if (drag_win == w) drag_win = NULL;
}

static void bring_to_front(Window *w) {
    w->z = next_z++;
}

static void minimize_window(Window *w) {
    w->minimized = true;
    if (focused == w) focused = NULL;
}

static Window *window_at(int mx, int my) {
    Window *best = NULL;
    int best_z = -1;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        Window *w = &windows[i];
        if (!w->active || w->minimized) continue;
        if (mx >= w->x && mx < w->x + w->w && my >= w->y && my < w->y + w->h) {
            if (w->z > best_z) {
                best = w;
                best_z = w->z;
            }
        }
    }
    return best;
}

// Returns: 0=miss, 1=drag area, 2=close, 3=minimize, 4=maximize
static int title_hit(Window *w, int mx, int my) {
    if (my < w->y + BORDER || my >= w->y + TITLE_H) return 0;
    if (mx < w->x + BORDER || mx >= w->x + w->w - BORDER) return 0;

    int btn_y = w->y + BORDER + 2;
    int btn_x_base = w->x + w->w - BORDER - 3;

    // Close
    int cx = btn_x_base - BTN_W;
    if (mx >= cx && mx < cx + BTN_W && my >= btn_y && my < btn_y + BTN_H)
        return 2;

    // Maximize
    int max_x = cx - BTN_W - 1;
    if (mx >= max_x && mx < max_x + BTN_W && my >= btn_y && my < btn_y + BTN_H)
        return 4;

    // Minimize
    int min_x = max_x - BTN_W - 1;
    if (mx >= min_x && mx < min_x + BTN_W && my >= btn_y && my < btn_y + BTN_H)
        return 3;

    return 1; // drag area
}

// ============================================================
// Terminal functions
// ============================================================
static void term_putchar(Window *w, char c) {
    if (c == '\n' || c == '\r') {
        w->cursor_col = 0;
        w->cursor_row++;
    } else if (c == '\b') {
        if (w->cursor_col > 0) w->cursor_col--;
    } else {
        if (w->cursor_col < 80 && w->cursor_row < 25) {
            w->text[w->cursor_row * 80 + w->cursor_col] = c;
        }
        w->cursor_col++;
        if (w->cursor_col >= 80) {
            w->cursor_col = 0;
            w->cursor_row++;
        }
    }
    // Scroll if needed
    if (w->cursor_row >= 25) {
        my_memmove(w->text, w->text + 80, 80 * 24);
        my_memset(w->text + 80 * 24, ' ', 80);
        w->cursor_row = 24;
    }
}

static void term_print(Window *w, const char *s) {
    while (*s) {
        term_putchar(w, *s);
        s++;
    }
}

static void term_prompt(Window *w) {
    term_print(w, CurrentPath);
    term_print(w, "> ");
}

// ============================================================
// File manager directory loading
// ============================================================
static void filemgr_load(Window *w) {
    w->file_count = 0;
    EFI_FILE_PROTOCOL *dir = RootDir;
    dir->SetPosition(dir, 0);
    uint8_t buf[512];
    while (w->file_count < 32) {
        UINTN size = sizeof(buf);
        if (dir->Read(dir, &size, buf) != EFI_SUCCESS || size == 0) break;
        CHAR16 *name = (CHAR16 *)(buf + 80);
        // Convert CHAR16 to char
        int j = 0;
        while (name[j] && j < 39) {
            w->files[w->file_count][j] = (char)(name[j] & 0xFF);
            j++;
        }
        w->files[w->file_count][j] = 0;
        w->file_count++;
    }
}

// ============================================================
// Terminal command execution
// ============================================================
static void term_exec(Window *w) {
    w->cmd[w->cmd_len] = 0;
    term_putchar(w, '\n');

    if (w->cmd_len == 0) {
        term_prompt(w);
        return;
    }

    if (my_strcmp(w->cmd, "help") == 0) {
        term_print(w, "Commands:\n");
        term_print(w, "  help  - show this\n");
        term_print(w, "  ls    - list files\n");
        term_print(w, "  cat X - show file\n");
        term_print(w, "  cd X  - change dir\n");
        term_print(w, "  mkdir X create dir\n");
        term_print(w, "  touch X create file\n");
        term_print(w, "  rm X  - delete file\n");
        term_print(w, "  edit X- edit file\n");
        term_print(w, "  run X - run .EFI\n");
        term_print(w, "  ramdisk - switch to RAMdisk\n");
        term_print(w, "  usb   - switch to USB\n");
        term_print(w, "  time clear exit\n");
    } else if (my_strcmp(w->cmd, "ls") == 0) {
        EFI_FILE_PROTOCOL *dir = RootDir;
        dir->SetPosition(dir, 0);
        uint8_t buf[512];
        while (1) {
            UINTN size = sizeof(buf);
            if (dir->Read(dir, &size, buf) != EFI_SUCCESS || size == 0) break;
            CHAR16 *name = (CHAR16 *)(buf + 80);
            // Convert and print
            while (*name) {
                term_putchar(w, (char)(*name & 0x7F));
                name++;
            }
            term_print(w, "  ");
        }
        term_putchar(w, '\n');
    } else if (my_starts(w->cmd, "cat ")) {
        char *fname = w->cmd + 4;
        // Convert char filename to CHAR16
        CHAR16 wname[128];
        int k = 0;
        while (fname[k] && k < 127) {
            wname[k] = (CHAR16)fname[k];
            k++;
        }
        wname[k] = 0;

        EFI_FILE_PROTOCOL *file;
        if (RootDir->Open(RootDir, &file, wname, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) {
            term_print(w, "Error: cannot open file\n");
        } else {
            uint8_t rbuf[256];
            while (1) {
                UINTN rsize = sizeof(rbuf) - 1;
                if (file->Read(file, &rsize, rbuf) != EFI_SUCCESS || rsize == 0) break;
                for (UINTN ri = 0; ri < rsize; ri++) {
                    char c = (char)rbuf[ri];
                    if (c == '\r') continue;
                    term_putchar(w, c);
                }
            }
            file->Close(file);
            term_putchar(w, '\n');
        }
    } else if (my_starts(w->cmd, "cd ")) {
        char *dname = w->cmd + 3;
        CHAR16 wname[128];
        int k = 0;
        while (dname[k] && k < 127) {
            wname[k] = (CHAR16)dname[k];
            k++;
        }
        wname[k] = 0;

        EFI_FILE_PROTOCOL *dir;
        if (RootDir->Open(RootDir, &dir, wname, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) {
            term_print(w, "Error: cannot open dir\n");
        } else {
            RootDir = dir;
            // Update current path
            if (my_strcmp(dname, "..") == 0) {
                // Go up: find last backslash and truncate
                int plen = my_strlen(CurrentPath);
                if (plen > 1) {
                    plen--; // skip trailing backslash
                    while (plen > 0 && CurrentPath[plen - 1] != '\\') plen--;
                    if (plen == 0) plen = 1; // keep root backslash
                    CurrentPath[plen] = 0;
                }
            } else if (dname[0] == '\\') {
                // Absolute path
                my_strcpy(CurrentPath, dname);
            } else {
                // Relative path: append
                int plen = my_strlen(CurrentPath);
                if (plen > 1 || CurrentPath[plen-1] != '\\') {
                    CurrentPath[plen++] = '\\';
                }
                my_strcpy(CurrentPath + plen, dname);
            }
        }
    } else if (my_strcmp(w->cmd, "time") == 0) {
        int hh, mm, ss;
        get_time(&hh, &mm, &ss);
        char buf[9];
        buf[0] = '0' + hh / 10;
        buf[1] = '0' + hh % 10;
        buf[2] = ':';
        buf[3] = '0' + mm / 10;
        buf[4] = '0' + mm % 10;
        buf[5] = ':';
        buf[6] = '0' + ss / 10;
        buf[7] = '0' + ss % 10;
        buf[8] = 0;
        term_print(w, buf);
        term_putchar(w, '\n');
    } else if (my_starts(w->cmd, "passwd ")) {
        char *newpw = w->cmd + 7;
        telnet_set_password(newpw);
        // Also save to EFI variable
        CHAR16 wname[] = u"dEFIantPasswd";
        EFI_GUID ag = {0xAA550001, 0xBEEF, 0xCAFE, {0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08}};
        int pwlen = my_strlen(newpw);
        ST->RuntimeServices->SetVariable(wname, &ag,
            EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
            pwlen + 1, newpw);
        term_print(w, "Password changed.\n");
    } else if (my_strcmp(w->cmd, "clear") == 0) {
        my_memset(w->text, ' ', 80 * 25);
        w->cursor_col = 0;
        w->cursor_row = 0;
        w->text_len = 0;
    } else if (my_strcmp(w->cmd, "ramdisk") == 0) {
        if (RamdiskRootDir) {
            RootDir = RamdiskRootDir;
            my_strcpy(CurrentPath, "RAM:\\");
            term_print(w, "Switched to RAMdisk\n");
        } else if (RamdiskCreated) {
            // Retry finding the filesystem
            EFI_GUID fs_guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
            UINTN hc = 0; EFI_HANDLE *hl = NULL;
            BS->ConnectController(RamdiskHandle, NULL, NULL, true);
            if (BS->LocateHandleBuffer(2, &fs_guid, NULL, &hc, &hl) == EFI_SUCCESS) {
                for (UINTN i = 0; i < hc; i++) {
                    EFI_GUID bio_guid = EFI_BLOCK_IO_PROTOCOL_GUID;
                    EFI_BLOCK_IO_PROTOCOL *bio = NULL;
                    if (BS->HandleProtocol(hl[i], &bio_guid, (void**)&bio) == EFI_SUCCESS) {
                        if (bio && bio->Media && bio->Media->MediaId == 0xAA55) {
                            EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *rdfs = NULL;
                            BS->HandleProtocol(hl[i], &fs_guid, (void**)&rdfs);
                            if (rdfs) {
                                rdfs->OpenVolume(rdfs, &RamdiskRootDir);
                                RootDir = RamdiskRootDir;
                                my_strcpy(CurrentPath, "RAM:\\");
                                term_print(w, "Switched to RAMdisk\n");
                                BS->FreePool(hl);
                                goto ramdisk_done;
                            }
                        }
                    }
                }
                BS->FreePool(hl);
            }
            term_print(w, "RAMdisk exists but FS not mounted.\n");
            term_print(w, "Use 'rwrite <name> <text>' to write.\n");
            ramdisk_done:;
        } else {
            term_print(w, "No RAMdisk. Create one in Disks first.\n");
        }
    } else if (my_strcmp(w->cmd, "usb") == 0) {
        RootDir = UsbRootDir;
        my_strcpy(CurrentPath, "USB:\\");
        term_print(w, "Switched to USB drive\n");
    } else if (my_starts(w->cmd, "rwrite ")) {
        // Write a file directly to ramdisk FAT32 root directory
        // Format: rwrite filename content
        if (!RamdiskCreated || !RamdiskBuf) {
            term_print(w, "No RAMdisk created.\n");
        } else {
            char *args = w->cmd + 7;
            char fname[12] = "           "; // 11 chars, space-padded (8.3)
            int ai = 0;
            // Parse filename (convert to 8.3 uppercase)
            int fi = 0;
            bool in_ext = false;
            while (args[ai] && args[ai] != ' ' && fi < 11) {
                char c = args[ai++];
                if (c == '.') { in_ext = true; fi = 8; continue; }
                if (c >= 'a' && c <= 'z') c -= 32; // uppercase
                if (!in_ext && fi < 8) fname[fi++] = c;
                else if (in_ext && fi < 11) fname[fi++] = c;
            }
            // Skip space to get content
            while (args[ai] == ' ') ai++;
            char *content = args + ai;
            int clen = my_strlen(content);

            // Find FAT32 root directory cluster and write entry
            uint16_t rsvd = (uint16_t)RamdiskBuf[14] | ((uint16_t)RamdiskBuf[15] << 8);
            uint32_t fat_sz = *(uint32_t*)(RamdiskBuf + 36);
            uint8_t spc = RamdiskBuf[13];
            uint32_t root_clus = *(uint32_t*)(RamdiskBuf + 44);
            uint32_t data_start = rsvd + 2 * fat_sz;
            uint32_t clus_off = data_start + (root_clus - 2) * spc;

            // Find a free directory entry in root cluster
            uint8_t *dir = RamdiskBuf + clus_off * 512;
            int entry_idx = -1;
            for (int i = 0; i < spc * 512 / 32; i++) {
                if (dir[i * 32] == 0x00 || dir[i * 32] == 0xE5) {
                    // Skip volume label entries
                    if (i == 0 && dir[11] == 0x08) continue;
                    entry_idx = i;
                    break;
                }
            }
            if (entry_idx < 0) {
                term_print(w, "Root dir full\n");
            } else {
                // Find a free cluster for file data
                uint32_t *fat = (uint32_t*)(RamdiskBuf + rsvd * 512);
                uint32_t free_clus = 0;
                uint32_t total_clus = (uint32_t)(RamdiskSize / 512 - data_start) / spc;
                for (uint32_t c = 3; c < total_clus + 2; c++) {
                    if ((fat[c] & 0x0FFFFFFF) == 0) { free_clus = c; break; }
                }
                if (free_clus == 0) {
                    term_print(w, "Disk full\n");
                } else {
                    // Write file data to cluster
                    uint32_t file_off = (data_start + (free_clus - 2) * spc) * 512;
                    my_memcpy(RamdiskBuf + file_off, content, clen);
                    // Mark cluster as end-of-chain in FAT (both copies)
                    fat[free_clus] = 0x0FFFFFFF;
                    uint32_t *fat2 = (uint32_t*)(RamdiskBuf + (rsvd + fat_sz) * 512);
                    fat2[free_clus] = 0x0FFFFFFF;
                    // Write directory entry
                    uint8_t *de = dir + entry_idx * 32;
                    my_memcpy(de, fname, 11);
                    de[11] = 0x20; // archive attribute
                    de[20] = (free_clus >> 16) & 0xFF;
                    de[21] = (free_clus >> 24) & 0xFF;
                    de[26] = free_clus & 0xFF;
                    de[27] = (free_clus >> 8) & 0xFF;
                    de[28] = clen & 0xFF;
                    de[29] = (clen >> 8) & 0xFF;
                    de[30] = (clen >> 16) & 0xFF;
                    de[31] = (clen >> 24) & 0xFF;
                    term_print(w, "Written to RAMdisk: ");
                    term_print(w, fname);
                    term_putchar(w, '\n');
                }
            }
        }
    } else if (my_starts(w->cmd, "mkdir ")) {
        char *dname = w->cmd + 6;
        CHAR16 wname[128];
        int k = 0;
        while (dname[k] && k < 127) { wname[k] = (CHAR16)dname[k]; k++; }
        wname[k] = 0;
        EFI_FILE_PROTOCOL *dir;
        if (RootDir->Open(RootDir, &dir, wname,
                EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                0x10) == EFI_SUCCESS) { // 0x10 = EFI_FILE_DIRECTORY attribute
            dir->Close(dir);
            term_print(w, "Directory created\n");
        } else {
            term_print(w, "Error: mkdir failed\n");
        }
    } else if (my_starts(w->cmd, "touch ")) {
        char *fname = w->cmd + 6;
        CHAR16 wname[128];
        int k = 0;
        while (fname[k] && k < 127) { wname[k] = (CHAR16)fname[k]; k++; }
        wname[k] = 0;
        EFI_FILE_PROTOCOL *file;
        if (RootDir->Open(RootDir, &file, wname,
                EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                0) == EFI_SUCCESS) {
            file->Close(file);
            term_print(w, "File created\n");
        } else {
            term_print(w, "Error: touch failed\n");
        }
    } else if (my_starts(w->cmd, "rm ")) {
        char *fname = w->cmd + 3;
        CHAR16 wname[128];
        int k = 0;
        while (fname[k] && k < 127) { wname[k] = (CHAR16)fname[k]; k++; }
        wname[k] = 0;
        EFI_FILE_PROTOCOL *file;
        if (RootDir->Open(RootDir, &file, wname,
                EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0) == EFI_SUCCESS) {
            EFI_STATUS st = file->Delete(file); // Delete also closes the handle
            if (st == EFI_SUCCESS) term_print(w, "Deleted\n");
            else term_print(w, "Error: delete failed\n");
        } else {
            term_print(w, "Error: cannot open file\n");
        }
    } else if (my_starts(w->cmd, "edit ")) {
        char *fname = w->cmd + 5;
        ed_open(fname);
        Window *nw = create_window(WIN_EDITOR, Editor.filename, 50, 30, 550, 400);
        if (nw) { focused = nw; }
    } else if (my_starts(w->cmd, "boot ")) {
        char *kname = w->cmd + 5;
        term_print(w, "Booting ");
        term_print(w, kname);
        term_print(w, "...\n");
        need_redraw = true;
        boot_by_name(kname);
        // If we get here, boot failed
        term_print(w, "Boot failed.\n");
    } else if (my_starts(w->cmd, "run ")) {
        char *fname = w->cmd + 4;
        CHAR16 wname[128];
        int k = 0;
        while (fname[k] && k < 127) { wname[k] = (CHAR16)fname[k]; k++; }
        wname[k] = 0;
        // Read EFI file into buffer
        EFI_FILE_PROTOCOL *file;
        if (RootDir->Open(RootDir, &file, wname, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) {
            term_print(w, "Error: cannot open file\n");
        } else {
            // Read into a static buffer (512KB max)
            static uint8_t exe_buf[512 * 1024];
            UINTN exe_size = sizeof(exe_buf);
            file->Read(file, &exe_size, exe_buf);
            file->Close(file);
            term_print(w, "Loading ");
            term_print(w, fname);
            term_print(w, "...\n");
            // Load and start the EFI image
            EFI_HANDLE child = NULL;
            EFI_STATUS st = BS->LoadImage(0, SelfImage, NULL, exe_buf, exe_size, &child);
            if (st != EFI_SUCCESS) {
                term_print(w, "LoadImage failed\n");
            } else {
                // Clear screen before handing over
                flip();
                BS->StartImage(child, NULL, NULL);
                // Child returned — redraw our GUI
                need_redraw = true;
                term_print(w, "Program exited.\n");
            }
        }
    } else if (my_strcmp(w->cmd, "exit") == 0) {
        close_window(w);
        return;
    } else {
        term_print(w, "Unknown command: ");
        term_print(w, w->cmd);
        term_putchar(w, '\n');
    }

    w->cmd_len = 0;
    if (w->active) term_prompt(w);
}

// ============================================================
// Content click handling
// ============================================================
static void progman_open(int icon_idx) {
    Window *nw = NULL;
    switch (icon_idx) {
        case 0: // Terminal
            nw = create_window(WIN_TERMINAL, "Terminal", 100, 80, 500, 320);
            if (nw) {
                term_print(nw, "dEFIant Terminal\n");
                term_print(nw, "Type 'help' for commands.\n\n");
                term_prompt(nw);
                focused = nw;
            }
            break;
        case 1: // Files
            nw = create_window(WIN_FILEMGR, "File Manager", 150, 60, 350, 300);
            if (nw) { filemgr_load(nw); focused = nw; }
            break;
        case 2: // Clock
            nw = create_window(WIN_CLOCK, "Clock", 250, 150, 250, 120);
            if (nw) focused = nw;
            break;
        case 3: // About
            nw = create_window(WIN_ABOUT, "About", 200, 120, 280, 140);
            if (nw) focused = nw;
            break;
        case 4: // Boot Manager
            load_boot_entries();
            nw = create_window(WIN_BOOTMGR, "Boot Manager", 80, 50, 420, 320);
            if (nw) { nw->selected = 0; focused = nw; }
            break;
        case 5: // EFI Variables
            load_efivars();
            nw = create_window(WIN_EFIVARS, "EFI Variables", 60, 40, 460, 380);
            if (nw) { nw->selected = 0; nw->scroll_top = 0; focused = nw; }
            break;
        case 6: // CPU Info
            load_cpuinfo();
            nw = create_window(WIN_CPUINFO, "CPU Information", 120, 60, 400, 320);
            if (nw) focused = nw;
            break;
        case 7: // Memory Map
            load_memmap();
            nw = create_window(WIN_MEMMAP, "Memory Map", 80, 40, 440, 380);
            if (nw) { nw->selected = 0; nw->scroll_top = 0; focused = nw; }
            break;
        case 8: // Disk Info
            load_diskinfo();
            nw = create_window(WIN_DISKINFO, "Disk Information", 100, 50, 400, 350);
            if (nw) focused = nw;
            break;
        case 9: // Boot Linux
            scan_for_kernels();
            BootLinuxSelected = 0;
            CmdlineEditing = false;
            nw = create_window(WIN_BOOTLINUX, "Boot Linux", 80, 60, 450, 320);
            if (nw) focused = nw;
            break;
        case 11: // USB
            load_usbinfo();
            nw = create_window(WIN_USBINFO, "USB Devices", 90, 50, 450, 380);
            if (nw) focused = nw;
            break;
        case 10: // Editor (new file)
            ed_open("NEWFILE.TXT");
            Editor.len = 0;
            Editor.buf[0] = 0;
            Editor.modified = false;
            ed_reindex();
            nw = create_window(WIN_EDITOR, "Editor - NEWFILE.TXT", 50, 30, 550, 400);
            if (nw) focused = nw;
            break;
        case 12: // Network Info
            load_netinfo();
            nw = create_window(WIN_NETINFO, "Network Info", 80, 50, 450, 350);
            if (nw) { nw->selected = 0; nw->scroll_top = 0; focused = nw; }
            break;
        case 13: // Secure Boot
            load_secboot();
            nw = create_window(WIN_SECBOOT, "Secure Boot Keys", 70, 40, 460, 380);
            if (nw) { nw->selected = 0; nw->scroll_top = 0; focused = nw; }
            break;
    }
    need_redraw = true;
}

static void content_click(Window *w, int mx, int my) {
    if (w->type == WIN_PROGMAN) {
        int cx = w->x + BORDER + 8;
        int cy = w->y + TITLE_H + BORDER + 8;
        int icon_spacing_x = 80;
        int icon_spacing_y = 70;

        for (int i = 0; i < PM_ICON_COUNT; i++) {
            int ix = cx + (i % 3) * icon_spacing_x;
            int iy = cy + (i / 3) * icon_spacing_y;
            if (mx >= ix && mx < ix + 48 && my >= iy && my < iy + 60) {
                pm_selected = i;
                progman_open(i);
                return;
            }
        }
    } else if (w->type == WIN_FILEMGR) {
        int fy = w->y + TITLE_H + BORDER;
        int rel_y = my - fy - 4;
        if (rel_y >= 0) {
            int idx = rel_y / (FONT_H + 2);
            if (idx >= 0 && idx < w->file_count) {
                // Try to enter directory
                char *fname = w->files[idx];
                CHAR16 wname[128];
                int k = 0;
                while (fname[k] && k < 127) {
                    wname[k] = (CHAR16)fname[k];
                    k++;
                }
                wname[k] = 0;

                EFI_FILE_PROTOCOL *dir;
                if (RootDir->Open(RootDir, &dir, wname, EFI_FILE_MODE_READ, 0) == EFI_SUCCESS) {
                    // Check if it's a directory by trying to read it
                    uint8_t tbuf[512];
                    UINTN tsize = sizeof(tbuf);
                    if (dir->Read(dir, &tsize, tbuf) == EFI_SUCCESS) {
                        // Looks like a directory; adopt it
                        dir->SetPosition(dir, 0);
                        RootDir = dir;
                        filemgr_load(w);
                    } else {
                        // Not a directory — open in text editor
                        dir->Close(dir);
                        ed_open(fname);
                        Window *nw = create_window(WIN_EDITOR, Editor.filename, 50, 30, 550, 400);
                        if (nw) focused = nw;
                    }
                }
                need_redraw = true;
            }
        }
    } else if (w->type == WIN_BOOTMGR) {
        // Check buttons at bottom
        int cx = w->x + BORDER + 4;
        int btn_y = w->y + w->h - BORDER - 22;
        if (my >= btn_y && my < btn_y + 18) {
            if (mx >= cx && mx < cx + 60) {
                // Move Up
                if (w->selected > 0) {
                    boot_move_entry(w->selected, w->selected - 1);
                    w->selected--;
                }
            } else if (mx >= cx + 70 && mx < cx + 142) {
                // Move Down
                if (w->selected < BootEntryCount - 1) {
                    boot_move_entry(w->selected, w->selected + 1);
                    w->selected++;
                }
            } else if (mx >= cx + 152 && mx < cx + 212) {
                // Refresh
                load_boot_entries();
                w->selected = 0;
            }
        } else {
            // Click on list item
            int list_y = w->y + TITLE_H + BORDER + 4 + FONT_H + 4;
            int idx = (my - list_y) / (FONT_H + 2);
            if (idx >= 0 && idx < BootEntryCount) {
                w->selected = idx;
            }
        }
        need_redraw = true;
    } else if (w->type == WIN_EFIVARS) {
        // Click on list item
        int list_y = w->y + TITLE_H + BORDER + 4 + FONT_H + 4;
        int idx = w->scroll_top + (my - list_y) / (FONT_H + 2);
        if (idx >= 0 && idx < EfiVarCount) {
            w->selected = idx;
        }
        need_redraw = true;
    } else if (w->type == WIN_DISKINFO) {
        int cx = w->x + BORDER + 6;
        int lh = FONT_H + 3;
        int btn_y = w->y + w->h - BORDER - 22;
        if (my >= btn_y && my < btn_y + 18) {
            if (mx >= cx && mx < cx + 72) {
                // Hide/Show selected disk
                int sel = w->selected;
                if (sel >= 0 && sel < DiskCount) {
                    if (DiskInfos[sel].hidden) unhide_disk(sel);
                    else hide_disk(sel);
                }
            } else if (mx >= cx + 82 && mx < cx + 154) {
                // Refresh
                load_diskinfo();
                w->selected = 0;
            } else if (mx >= cx + 164 && mx < cx + 264 && !RamdiskCreated) {
                // Create 256MB RAMdisk
                create_ramdisk(256 * 1024);
            }
        } else {
            // Click on disk entry
            int list_y = w->y + TITLE_H + BORDER + 4 + lh + 4;
            int idx = (my - list_y) / (lh * 4 + 8);
            if (idx >= 0 && idx < DiskCount) w->selected = idx;
        }
        need_redraw = true;
    } else if (w->type == WIN_BOOTLINUX) {
        int cx = w->x + BORDER + 6;
        int cy = w->y + TITLE_H + BORDER + 4;
        int lh = FONT_H + 3;

        // Click on kernel list
        int list_y = cy + lh + 2;
        int list_count = KernelCount > 8 ? 8 : KernelCount;
        if (my >= list_y && my < list_y + list_count * lh) {
            int idx = (my - list_y) / lh;
            if (idx >= 0 && idx < KernelCount) BootLinuxSelected = idx;
        }

        // Click on buttons
        // Button Y position
        int ky = list_y + list_count * lh + 8 + lh + FONT_H + 12;
        if (my >= ky && my < ky + 20) {
            if (!CmdlineEditing) {
                if (mx >= cx && mx < cx + 80) {
                    // Boot button
                    boot_kernel(BootLinuxSelected);
                    // If we return, boot failed
                    need_redraw = true;
                } else if (mx >= cx + 90 && mx < cx + 170) {
                    // Edit Cmd button
                    CmdlineEditing = true;
                    CmdlineCursor = CmdlineLen;
                } else if (mx >= cx + 180 && mx < cx + 260) {
                    // Rescan
                    scan_for_kernels();
                    BootLinuxSelected = 0;
                }
            } else {
                if (mx >= cx && mx < cx + 80) {
                    // Done button
                    CmdlineEditing = false;
                }
            }
        }
        need_redraw = true;
    }
}

// ============================================================
// Taskbar click handling
// ============================================================
static void taskbar_click(int mx, int my) {
    // Start button
    if (mx >= 2 && mx < 58 && my >= DESKTOP_H + 2 && my < DESKTOP_H + TASKBAR_H - 2) {
        // Toggle Program Manager: if minimized, restore; if not, bring to front
        for (int i = 0; i < MAX_WINDOWS; i++) {
            if (windows[i].active && windows[i].type == WIN_PROGMAN) {
                if (windows[i].minimized) windows[i].minimized = false;
                bring_to_front(&windows[i]);
                focused = &windows[i];
                need_redraw = true;
                return;
            }
        }
        // No Program Manager found, create one
        Window *w = create_window(WIN_PROGMAN, "Program Manager", 50, 10, 300, 350);
        if (w) focused = w;
        need_redraw = true;
        return;
    }

    // Taskbar window buttons
    int bx = 62;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (windows[i].active) {
            int bw = 100;
            if (bx + bw > SCREEN_W - 60) break;
            if (mx >= bx && mx < bx + bw) {
                if (windows[i].minimized) {
                    windows[i].minimized = false;
                }
                bring_to_front(&windows[i]);
                focused = &windows[i];
                need_redraw = true;
                return;
            }
            bx += bw + 2;
        }
    }
}

// ============================================================
// Entry Point
// ============================================================
EFI_STATUS EFIAPI efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable) {
    ST = SystemTable;
    BS = ST->BootServices;
    SelfImage = ImageHandle;

    // Mount filesystem
    EFI_GUID fs_guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs;
    if (BS->LocateProtocol(&fs_guid, NULL, (void **)&fs) != EFI_SUCCESS) {
        print(u"No FS\r\n");
        for (;;);
    }
    fs->OpenVolume(fs, &RootDir);
    UsbRootDir = RootDir;

    // Mount GOP
    EFI_GUID gop_guid = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
    BS->LocateProtocol(&gop_guid, NULL, (void **)&GOP);
    if (GOP) {
        Framebuffer = (uint32_t *)(uintptr_t)GOP->Mode->FrameBufferBase;
        Pitch = GOP->Mode->Info->PixelsPerScanLine;
        print(u"GOP OK\r\n");
    } else {
        print(u"NO GOP\r\n");
        for (;;);
    }

    // Init PS/2 mouse
    mouse_init();
    print(u"MOUSE OK\r\n");

    // Start telnet server (works if firmware has TCP4 stack)
    telnet_init(ST, BS);
    if (telnet_active()) print(u"TELNET OK (port 2323)\r\n");

    // Initialize window array
    my_memset(windows, 0, sizeof(windows));

    // Check for autoboot.cfg — if present, skip GUI and boot directly
    {
        EFI_FILE_PROTOCOL *abf;
        if (RootDir->Open(RootDir, &abf, u"autoboot.cfg", EFI_FILE_MODE_READ, 0) == EFI_SUCCESS) {
            char abuf[128];
            UINTN asize = sizeof(abuf) - 1;
            abf->Read(abf, &asize, abuf);
            abf->Close(abf);
            abuf[asize] = 0;
            // Trim newline/CR
            for (int i = 0; i < (int)asize; i++) {
                if (abuf[i] == '\r' || abuf[i] == '\n') { abuf[i] = 0; break; }
            }
            if (abuf[0]) {
                print(u"autoboot.cfg found: ");
                CHAR16 amsg[128];
                for (int i = 0; abuf[i] && i < 127; i++) amsg[i] = (CHAR16)abuf[i];
                amsg[asize] = 0;
                print(amsg);
                print(u"\r\n");
                boot_by_name(abuf);
                // If boot failed, fall through to GUI
                print(u"Autoboot failed, starting GUI...\r\n");
            }
        }
    }

    // Create Program Manager
    Window *pm = create_window(WIN_PROGMAN, "Program Manager", 50, 10, 300, 350);
    focused = pm;

    need_redraw = true;

    while (1) {
        // ---- Keyboard ----
        EFI_INPUT_KEY key;
        if (ST->ConIn->ReadKeyStroke(ST->ConIn, &key) == EFI_SUCCESS) {
            if (focused && focused->active && focused->type == WIN_EDITOR) {
                if (key.ScanCode == 0x17) { // ESC closes editor
                    Editor.active = false;
                    close_window(focused);
                } else {
                    ed_handle_key(&key);
                }
            } else if (focused && focused->active && focused->type == WIN_TERMINAL) {
                Window *tw = focused;
                if (key.UnicodeChar == 13) { // Enter
                    term_exec(tw);
                } else if (key.UnicodeChar == 8) { // Backspace
                    if (tw->cmd_len > 0) {
                        tw->cmd_len--;
                        if (tw->cursor_col > 0) {
                            tw->cursor_col--;
                            tw->text[tw->cursor_row * 80 + tw->cursor_col] = ' ';
                        }
                    }
                } else if (key.UnicodeChar >= 32 && key.UnicodeChar < 127) {
                    if (tw->cmd_len < 127) {
                        tw->cmd[tw->cmd_len++] = (char)key.UnicodeChar;
                        term_putchar(tw, (char)key.UnicodeChar);
                    }
                }
            } else if (focused && focused->active && focused->type == WIN_BOOTMGR) {
                // Arrow keys: ScanCode 1=Up, 2=Down
                if (key.ScanCode == 1 && focused->selected > 0) focused->selected--;
                if (key.ScanCode == 2 && focused->selected < BootEntryCount - 1) focused->selected++;
            } else if (focused && focused->active && focused->type == WIN_DISKINFO) {
                if (key.ScanCode == 1 && focused->selected > 0) focused->selected--;
                if (key.ScanCode == 2 && focused->selected < DiskCount - 1) focused->selected++;
                if (key.UnicodeChar == 'h' || key.UnicodeChar == 'H') {
                    int sel = focused->selected;
                    if (sel >= 0 && sel < DiskCount) {
                        if (DiskInfos[sel].hidden) unhide_disk(sel);
                        else hide_disk(sel);
                    }
                }
                if ((key.UnicodeChar == 'r' || key.UnicodeChar == 'R') && !RamdiskCreated) {
                    create_ramdisk(256 * 1024);
                }
            } else if (focused && focused->active && focused->type == WIN_MEMMAP) {
                int visible = (focused->h - TITLE_H - BORDER * 2 - 30 - FONT_H) / (FONT_H + 2);
                if (key.ScanCode == 1 && focused->selected > 0) {
                    focused->selected--;
                    if (focused->selected < focused->scroll_top) focused->scroll_top = focused->selected;
                }
                if (key.ScanCode == 2 && focused->selected < MemMapCount - 1) {
                    focused->selected++;
                    if (focused->selected >= focused->scroll_top + visible) focused->scroll_top = focused->selected - visible + 1;
                }
            } else if (focused && focused->active && focused->type == WIN_EFIVARS) {
                int visible = (focused->h - TITLE_H - BORDER * 2 - 16 - FONT_H) / (FONT_H + 2);
                if (key.ScanCode == 1) { // Up
                    if (focused->selected > 0) focused->selected--;
                    if (focused->selected < focused->scroll_top) focused->scroll_top = focused->selected;
                }
                if (key.ScanCode == 2) { // Down
                    if (focused->selected < EfiVarCount - 1) focused->selected++;
                    if (focused->selected >= focused->scroll_top + visible) focused->scroll_top = focused->selected - visible + 1;
                }
            } else if (focused && focused->active && focused->type == WIN_BOOTLINUX) {
                if (CmdlineEditing) {
                    // Editing command line
                    if (key.UnicodeChar == 13 || key.ScanCode == 0x17) {
                        CmdlineEditing = false; // Enter or ESC exits edit mode
                    } else if (key.UnicodeChar == 8) { // Backspace
                        if (CmdlineLen > 0) {
                            CmdlineLen--;
                            CmdlineCursor = CmdlineLen;
                            KernelCmdline[CmdlineLen] = 0;
                        }
                    } else if (key.UnicodeChar >= 32 && key.UnicodeChar < 127 && CmdlineLen < 254) {
                        KernelCmdline[CmdlineLen++] = (char)key.UnicodeChar;
                        KernelCmdline[CmdlineLen] = 0;
                        CmdlineCursor = CmdlineLen;
                    }
                } else {
                    // Not editing — arrow keys select kernel, Enter boots
                    if (key.ScanCode == 1 && BootLinuxSelected > 0) BootLinuxSelected--;
                    if (key.ScanCode == 2 && BootLinuxSelected < KernelCount - 1) BootLinuxSelected++;
                    if (key.UnicodeChar == 13 && KernelCount > 0) {
                        boot_kernel(BootLinuxSelected);
                        // If boot_kernel returns, it failed
                    }
                }
            } else if (focused && focused->active && focused->type == WIN_NETINFO) {
                if (key.ScanCode == 1 && focused->selected > 0) focused->selected--;
                if (key.ScanCode == 2 && focused->selected < NicCount - 1) focused->selected++;
            } else if (focused && focused->active && focused->type == WIN_SECBOOT) {
                int visible = (focused->h - TITLE_H - BORDER * 2 - 8) / (FONT_H + 3);
                if (key.ScanCode == 1) {
                    if (focused->selected > 0) focused->selected--;
                    if (focused->selected < focused->scroll_top) focused->scroll_top = focused->selected;
                }
                if (key.ScanCode == 2) {
                    if (focused->selected < SecBootLineCount - 1) focused->selected++;
                    if (focused->selected >= focused->scroll_top + visible) focused->scroll_top = focused->selected - visible + 1;
                }
            } else if (focused && focused->active && focused->type == WIN_PROGMAN) {
                // Program Manager keyboard navigation
                if (key.ScanCode == 4) { // Right arrow
                    pm_selected = (pm_selected + 1) % PM_ICON_COUNT;
                } else if (key.ScanCode == 3) { // Left arrow
                    pm_selected = (pm_selected + PM_ICON_COUNT - 1) % PM_ICON_COUNT;
                } else if (key.ScanCode == 2) { // Down arrow
                    if (pm_selected + 3 < PM_ICON_COUNT) pm_selected += 3;
                } else if (key.ScanCode == 1) { // Up arrow
                    if (pm_selected >= 3) pm_selected -= 3;
                } else if (key.UnicodeChar == 13) { // Enter - open selected
                    progman_open(pm_selected);
                }
            }

            // Global shortcuts (all window types)
            if (key.ScanCode == 0x17) { // ESC closes focused window (unless it's progman)
                if (focused && focused->active && focused->type != WIN_PROGMAN) {
                    close_window(focused);
                }
            }
            if (key.UnicodeChar == 9) { // Tab cycles focus between windows
                // Find next active window after current focused
                int start = -1;
                for (int i = 0; i < MAX_WINDOWS; i++) {
                    if (&windows[i] == focused) { start = i; break; }
                }
                for (int j = 1; j <= MAX_WINDOWS; j++) {
                    int idx = (start + j) % MAX_WINDOWS;
                    if (windows[idx].active && !windows[idx].minimized) {
                        bring_to_front(&windows[idx]);
                        focused = &windows[idx];
                        break;
                    }
                }
            }

            need_redraw = true;
        }

        // ---- Mouse ----
        MousePacket mp;
        if (mouse_poll(&mp)) {
            restore_cursor();
            MouseX += mp.dx;
            MouseY += mp.dy;
            clamp(&MouseX, 0, SCREEN_W - 16);
            clamp(&MouseY, 0, SCREEN_H - 16);

            bool btn = mp.buttons & 1;
            bool prev = PrevButton & 1;

            if (drag_win && btn) {
                // Continue dragging
                drag_win->x = MouseX - drag_off_x;
                drag_win->y = MouseY - drag_off_y;
                clamp(&drag_win->x, 0, SCREEN_W - 50);
                clamp(&drag_win->y, 0, SCREEN_H - 50);
                need_redraw = true;
            } else if (drag_win && !btn) {
                // Drop
                drag_win = NULL;
            } else if (btn && !prev) {
                // Just pressed
                if (MouseY >= DESKTOP_H) {
                    // Taskbar click
                    taskbar_click(MouseX, MouseY);
                } else {
                    Window *w = window_at(MouseX, MouseY);
                    if (w) {
                        bring_to_front(w);
                        focused = w;
                        int hit = title_hit(w, MouseX, MouseY);
                        if (hit == 1) {
                            // Start drag
                            drag_win = w;
                            drag_off_x = MouseX - w->x;
                            drag_off_y = MouseY - w->y;
                        }
                        need_redraw = true;
                    }
                }
            } else if (!btn && prev) {
                // Just released
                if (MouseY >= DESKTOP_H) {
                    // Taskbar release already handled by press
                } else {
                    Window *w = window_at(MouseX, MouseY);
                    if (w) {
                        int hit = title_hit(w, MouseX, MouseY);
                        if (hit == 2) {
                            close_window(w);
                            need_redraw = true;
                        } else if (hit == 3) {
                            minimize_window(w);
                            need_redraw = true;
                        } else if (hit == 4) {
                            // Maximize: toggle
                            if (w->w == SCREEN_W && w->h == DESKTOP_H) {
                                w->x = 50; w->y = 30;
                                w->w = 350; w->h = 300;
                            } else {
                                w->x = 0; w->y = 0;
                                w->w = SCREEN_W; w->h = DESKTOP_H;
                            }
                            need_redraw = true;
                        } else if (hit == 0) {
                            // Click in content area
                            content_click(w, MouseX, MouseY);
                        }
                    }
                }
            }

            PrevButton = mp.buttons;
            need_redraw = true;
        }

        // ---- Periodic clock update ----
        {
            static int tick = 0;
            if (++tick >= 500) {
                tick = 0;
                need_redraw = true;
            }
        }

        // ---- Redraw ----
        if (need_redraw) {
            draw_desktop();
            draw_taskbar();

            // Sort windows by z (simple selection) and draw
            int order[MAX_WINDOWS];
            int count = 0;
            for (int i = 0; i < MAX_WINDOWS; i++) {
                if (windows[i].active && !windows[i].minimized)
                    order[count++] = i;
            }
            // Insertion sort by z ascending
            for (int i = 1; i < count; i++) {
                int tmp = order[i];
                int j = i - 1;
                while (j >= 0 && windows[order[j]].z > windows[tmp].z) {
                    order[j + 1] = order[j];
                    j--;
                }
                order[j + 1] = tmp;
            }
            for (int i = 0; i < count; i++) {
                draw_window(&windows[order[i]]);
            }

            save_cursor();
            draw_cursor();
            flip();
            need_redraw = false;
        }

        telnet_poll();
        stall(1000);
    }

    return EFI_SUCCESS;
}
