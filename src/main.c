/*
 * Amstrad CPC 464 / 664 / 6128 / 464 Plus / 6128 Plus emulator with
 * SDL 3.
 *
 * The Pi's side (window, sound, keyboard, setup screen, web page, console,
 * settings, the data folder) is the shared runtime in ../sdlemu, the CPC
 * esp32cpc's (../esp32cpc/components/cpc); this file plugs one into the
 * other, as esp32cpc's main/main.c does on the boards (and mostly is that
 * file): memory, ROMs, settings, keyboard map, disks and the cartridge
 * slot, status.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "emu/log.h"
#include "emu/emu.h"
#include "emu/thread.h"
#include "cpc.h"
#include "rom_store.h"
#include "settings.h"

static const char *TAG = "main";

static const char *const model_names[] = { "464", "664", "6128", "464+", "6128+", "" };
static const char *const model_full[] = {
    "Amstrad CPC 464", "Amstrad CPC 664", "Amstrad CPC 6128", "Amstrad 464 Plus", "Amstrad 6128 Plus",
};

#define RAM_MAX     (128 * 1024)

static cpc_config_t s_cfg;
static uint8_t *s_rom[3];               /* OS, BASIC, AMSDOS */
static uint8_t *s_cart;                 /* the Plus system cartridge */
static char s_rom_text[96];

/* ---- Memory ----
 *
 * Everything at power-on, before the screen, WiFi and Bluetooth fragment
 * PSRAM: RAM for the largest model (128 KB, so changing the model never
 * needs a restart), the ROMs, the system cartridge and the picture.
 */
static void reserve_memory(void)
{
    settings_load();
    s_cfg.ram = malloc(RAM_MAX);
    for (int i = 0; i < 3; i++) {
        s_rom[i] = malloc(CPC_ROM_SIZE);
    }
    s_cart = malloc(CPC_CART_MAX);
    s_cfg.frame = calloc(CPC_SCREEN_WIDTH * CPC_SCREEN_HEIGHT, sizeof(uint16_t));
}

static void storage(bool sd_card)
{
    emu_set_drive_info(sd_card ? "Disks in the data folder's cpc/, cartridges in cpc/roms" : "No data folder: no disks");
}

/* ---- Starting ---- */

static bool missing(const char *what)
{
    static char message[1400];
    snprintf(message, sizeof(message), "No %s ROM: copy %s into %s.", model_full[settings.model], what,
             emu_rom_dir());
    emu_set_message(message);
    return false;
}

static bool start(void)
{
    if (s_cfg.ram == NULL || s_cfg.frame == NULL || s_cart == NULL) {
        emu_set_message("Not enough memory: see the log.");
        return false;
    }
    cpc_model_t model = settings.model;
    s_cfg.model = model;
    s_cfg.crtc_type = settings.crtc <= 2 ? settings.crtc : 0;
    s_cfg.ram_size = settings_ram_kb() * 1024;
    s_cfg.os = s_cfg.basic = s_cfg.amsdos = NULL;
    s_cfg.system_cart = NULL;
    s_cfg.system_cart_size = 0;

    if (cpc_model_is_plus(model)) {
        const char *name = "";
        uint32_t size = rom_store_system_cart(s_cart, &name);
        if (size == 0) {
            return missing("system.cpr (or osplus.rom and basicplus.rom)");
        }
        s_cfg.system_cart = s_cart;
        s_cfg.system_cart_size = size;
        snprintf(s_rom_text, sizeof(s_rom_text), "%s, %u KB", name, (unsigned)(size / 1024));
    } else {
        static const rom_id_t os[] = { ROM_OS464, ROM_OS664, ROM_OS6128 };
        static const rom_id_t basic[] = { ROM_BASIC10, ROM_BASIC664, ROM_BASIC11 };
        if (!rom_store_load(os[model], s_rom[0])) {
            return missing(rom_store_name(os[model]));
        }
        if (!rom_store_load(basic[model], s_rom[1])) {
            return missing(rom_store_name(basic[model]));
        }
        s_cfg.os = s_rom[0];
        s_cfg.basic = s_rom[1];
        s_cfg.amsdos = rom_store_load(ROM_AMSDOS, s_rom[2]) ? s_rom[2] : NULL;
        snprintf(s_rom_text, sizeof(s_rom_text), "%s, %s%s", rom_store_name(os[model]),
                 rom_store_name(basic[model]), s_cfg.amsdos ? ", amsdos.rom" : " (no disc ROM)");
    }
    if (!cpc_init(&s_cfg)) {
        emu_set_message("The CPC could not be set up: see the log.");
        return false;
    }
    EMU_LOGI(TAG, "%s, %u KB: %s", model_full[model], settings_ram_kb(), s_rom_text);
    return true;
}

static void screen_mode(emu_screen_t *mode)
{
    mode->width = CPC_SCREEN_WIDTH;
    mode->height = CPC_SCREEN_HEIGHT;
    mode->hz = CPC_SCREEN_HZ;
}

/* ---- Keyboard, joystick, mouse ----
 *
 * Keys by position (a UK/US keyboard onto the CPC's): F1-F10 are the
 * CPC's f1-f0 keypad keys, the numeric keypad is joystick 0 (8 4 6 2 and
 * the diagonals, 0 or 5 fire, Enter fire 1 ... see below), F12 makes the
 * cursor keys the joystick too (Alt: fire). Gamepads are joystick 0 too
 * (the runtime's: A fire, B fire 1).
 */
enum {
    CPC_KEY_SHIFT = 21,
    MOD_PASS = 0,       /* leave physical Shift as held */
    MOD_PLAIN,          /* force CPC SHIFT up */
    MOD_SHIFT,          /* force CPC SHIFT down */
};

typedef struct {
    uint8_t key, mod;   /* key: CPC key | 0x80 (0 = none) */
} cpc_kmap_t;

#define K(n)        ((n) | 0x80)
#define PASS(n)     { K(n), MOD_PASS }
#define PLAIN(n)    { K(n), MOD_PLAIN }
#define SHIFTED(n)  { K(n), MOD_SHIFT }

static const cpc_kmap_t usage_to_cpc[0x68] = {
    [0x04] = PASS(69), [0x05] = PASS(54), [0x06] = PASS(62), [0x07] = PASS(61),     /* a b c d */
    [0x08] = PASS(58), [0x09] = PASS(53), [0x0A] = PASS(52), [0x0B] = PASS(44),     /* e f g h */
    [0x0C] = PASS(35), [0x0D] = PASS(45), [0x0E] = PASS(37), [0x0F] = PASS(36),     /* i j k l */
    [0x10] = PASS(38), [0x11] = PASS(46), [0x12] = PASS(34), [0x13] = PASS(27),     /* m n o p */
    [0x14] = PASS(67), [0x15] = PASS(50), [0x16] = PASS(60), [0x17] = PASS(51),     /* q r s t */
    [0x18] = PASS(42), [0x19] = PASS(55), [0x1A] = PASS(59), [0x1B] = PASS(63),     /* u v w x */
    [0x1C] = PASS(43), [0x1D] = PASS(71),                                           /* y z */
    [0x1E] = PASS(64), [0x1F] = PASS(65), [0x20] = PASS(57), [0x21] = PASS(56),     /* 1 2 3 4 */
    [0x22] = PASS(49), [0x23] = PASS(48), [0x24] = PASS(41), [0x25] = PASS(40),     /* 5 6 7 8 */
    [0x26] = PASS(33), [0x27] = PASS(32),                                           /* 9 0 */
    [0x28] = PASS(18),      /* Return */
    [0x29] = PASS(66),      /* Esc */
    [0x2A] = PASS(79),      /* Backspace -> DEL */
    [0x2B] = PASS(68),      /* Tab */
    [0x2C] = PASS(47),      /* Space */
    [0x2D] = PLAIN(25),     /* - -> - */
    [0x2E] = SHIFTED(25),   /* = -> Shift+- (=) */
    [0x2F] = PLAIN(17),     /* [ -> [ */
    [0x30] = PLAIN(19),     /* ] -> ] */
    [0x31] = PLAIN(22),     /* \ -> \ */
    [0x32] = PLAIN(22),     /* non-US # -> \ */
    [0x33] = PLAIN(28),     /* ; -> ; */
    [0x34] = SHIFTED(41),   /* ' -> Shift+7 (') */
    [0x35] = SHIFTED(22),   /* ` -> Shift+\ (`) */
    [0x36] = PASS(39),      /* , (<) */
    [0x37] = PASS(31),      /* . (>) */
    [0x38] = PASS(30),      /* / (?) */
    [0x39] = PASS(70),      /* Caps Lock */
    [0x3A] = PASS(13), [0x3B] = PASS(14), [0x3C] = PASS(5),  [0x3D] = PASS(20),     /* F1-F4 -> f1-f4 */
    [0x3E] = PASS(12), [0x3F] = PASS(4),  [0x40] = PASS(10), [0x41] = PASS(11),     /* F5-F8 */
    [0x42] = PASS(3),  [0x43] = PASS(15), [0x44] = PASS(7),                         /* F9 F10 F11 -> f9 f0 f. */
    [0x49] = PASS(9),       /* Insert -> COPY */
    [0x4C] = PASS(16),      /* Delete -> CLR */
    [0x4F] = PASS(1),       /* Right */
    [0x50] = PASS(8),       /* Left */
    [0x51] = PASS(2),       /* Down */
    [0x52] = PASS(0),       /* Up */
    [0x58] = PASS(6),       /* keypad Enter -> ENTER */
    [0x64] = SHIFTED(22),   /* ISO ` (left of Z) -> Shift+\ (`) */
};

static const cpc_kmap_t shifted_to_cpc[0x65] = {
    [0x1F] = PLAIN(26),     /* @ (Shift+2) -> @ */
    [0x23] = PLAIN(24),     /* ^ (Shift+6) -> ^ */
    [0x24] = SHIFTED(48),   /* & (Shift+7) -> Shift+6 */
    [0x25] = SHIFTED(29),   /* * (Shift+8) -> Shift+: */
    [0x26] = SHIFTED(40),   /* ( (Shift+9) -> Shift+8 */
    [0x27] = SHIFTED(33),   /* ) (Shift+0) -> Shift+9 */
    [0x2D] = SHIFTED(32),   /* _ (Shift+-) -> Shift+0 */
    [0x2E] = SHIFTED(28),   /* + (Shift+=) -> Shift+; */
    [0x2F] = SHIFTED(17),   /* { (Shift+[) -> Shift+[ */
    [0x30] = SHIFTED(19),   /* } (Shift+]) -> Shift+] */
    [0x31] = SHIFTED(26),   /* | (Shift+\) -> Shift+@ */
    [0x32] = SHIFTED(26),   /* | (ISO #) -> Shift+@ */
    [0x33] = PLAIN(29),     /* : (Shift+;) -> : */
    [0x34] = SHIFTED(65),   /* " (Shift+') -> Shift+2 */
    [0x35] = SHIFTED(24),   /* ~ (Shift+`) -> £ */
    [0x64] = SHIFTED(24),   /* ~ (ISO Shift+`) -> £ */
};

/* Modifiers $E0-$E7: LCtrl LShift LAlt LGUI RCtrl RShift RAlt RGUI */
static const uint8_t modifier_to_cpc[8] = { 23, 21, 9, 0xFF, 23, 21, 9, 0xFF };

static uint8_t s_modifiers;
static int s_force_shift, s_suppress_shift;
static bool s_cur_shift;
static uint8_t s_key_count[80];
static cpc_kmap_t s_held[256];
static emu_mutex_t s_key_lock = EMU_MUTEX_INIT;
static struct {
    bool active;
    bool pressed_sent;
    bool released;
    uint8_t usage;
    uint8_t key;
    int wait;
    int hold;
} s_defer;
static uint8_t s_joy_pad, s_joy_arrows, s_joy_gamepads[EMU_PADS];
static bool s_arrows_joystick;

static void cpc_key_ref(uint8_t key, bool down)
{
    if (key >= 80) {
        return;
    }
    bool was = s_key_count[key] > 0;
    s_key_count[key] = down ? s_key_count[key] + 1 : s_key_count[key] ? s_key_count[key] - 1 : 0;
    bool now = s_key_count[key] > 0;
    if (was != now) {
        cpc_key(key, now);
    }
}

static void sync_shift(void)
{
    bool shift = (s_force_shift > 0) || ((s_modifiers & ((1u << 1) | (1u << 5))) && s_suppress_shift == 0);
    if (shift != s_cur_shift) {
        s_cur_shift = shift;
        cpc_key_ref(CPC_KEY_SHIFT, shift);
    }
}

static void run_frame(void)
{
    emu_mutex_lock(&s_key_lock);
    if (s_defer.active) {
        if (!s_defer.pressed_sent) {
            if (--s_defer.wait <= 0) {
                cpc_key_ref(s_defer.key, true);
                s_defer.pressed_sent = true;
            }
        } else {
            if (s_defer.hold > 0) {
                s_defer.hold--;
            }
            if (s_defer.released && s_defer.hold <= 0) {
                cpc_key_ref(s_defer.key, false);
                s_suppress_shift--;
                sync_shift();
                s_defer.active = false;
            }
        }
    }
    emu_mutex_unlock(&s_key_lock);
    cpc_run_frame();
}

static void joystick_update(void)
{
    uint8_t b = s_joy_pad | s_joy_arrows;
    for (int i = 0; i < EMU_PADS; i++) {
        b |= s_joy_gamepads[i];
    }
    cpc_joystick(b);
}

/* The runtime's gamepads: every one joystick 0, A the usual fire (FIRE2) */
static void gamepad(int pad, const emu_pad_t *p)
{
    s_joy_gamepads[pad] = (uint8_t)((p->buttons & EMU_PAD_UP ? CPC_JOY_UP : 0) |
                                    (p->buttons & EMU_PAD_DOWN ? CPC_JOY_DOWN : 0) |
                                    (p->buttons & EMU_PAD_LEFT ? CPC_JOY_LEFT : 0) |
                                    (p->buttons & EMU_PAD_RIGHT ? CPC_JOY_RIGHT : 0) |
                                    (p->buttons & EMU_PAD_FIRE ? CPC_JOY_FIRE2 : 0) |
                                    (p->buttons & EMU_PAD_FIRE2 ? CPC_JOY_FIRE1 : 0));
    joystick_update();
}

/* Numeric keypad: directions and fire */
static bool keypad_joystick(uint8_t usage, bool pressed)
{
    static const uint8_t bits[] = {
        [0x59 - 0x59] = CPC_JOY_DOWN | CPC_JOY_LEFT, CPC_JOY_DOWN, CPC_JOY_DOWN | CPC_JOY_RIGHT,
        CPC_JOY_LEFT, CPC_JOY_FIRE2, CPC_JOY_RIGHT,
        CPC_JOY_UP | CPC_JOY_LEFT, CPC_JOY_UP, CPC_JOY_UP | CPC_JOY_RIGHT,
        CPC_JOY_FIRE2,                          /* 0 */
        CPC_JOY_FIRE1,                          /* . */
    };
    if (usage < 0x59 || usage > 0x63) {
        return false;
    }
    uint8_t b = bits[usage - 0x59];
    s_joy_pad = pressed ? s_joy_pad | b : s_joy_pad & ~b;
    joystick_update();
    return true;
}

static void hid_key(uint8_t usage, bool pressed)
{
    if (usage >= 0xE0 && usage <= 0xE7) {
        int bit = usage - 0xE0;
        if (s_arrows_joystick && (bit == 2 || bit == 6)) {
            /* Alt is fire while the cursor keys are the joystick */
            s_joy_arrows = pressed ? s_joy_arrows | CPC_JOY_FIRE2 : s_joy_arrows & ~CPC_JOY_FIRE2;
            joystick_update();
            return;
        }
        uint8_t key = modifier_to_cpc[bit];
        if (key == 0xFF) {
            return;
        }
        uint8_t mask = 0;
        for (int i = 0; i < 8; i++) {
            mask |= modifier_to_cpc[i] == key ? 1u << i : 0;
        }
        bool was = (s_modifiers & mask) != 0;
        emu_mutex_lock(&s_key_lock);
        s_modifiers = pressed ? s_modifiers | (1u << bit) : s_modifiers & ~(1u << bit);
        if (key == CPC_KEY_SHIFT) {
            sync_shift();
        } else {
            bool now = (s_modifiers & mask) != 0;
            if (was != now) {
                cpc_key_ref(key, now);
            }
        }
        emu_mutex_unlock(&s_key_lock);
        return;
    }
    if (usage == 0x45) {            /* F12: cursor keys <-> joystick */
        if (pressed) {
            s_arrows_joystick = !s_arrows_joystick;
            s_joy_arrows = 0;
            joystick_update();
            EMU_LOGI(TAG, "cursor keys: %s", s_arrows_joystick ? "joystick" : "cursor keys");
        }
        return;
    }
    if (s_arrows_joystick && usage >= 0x4F && usage <= 0x52) {
        static const uint8_t dir[4] = { CPC_JOY_RIGHT, CPC_JOY_LEFT, CPC_JOY_DOWN, CPC_JOY_UP };
        uint8_t b = dir[usage - 0x4F];
        s_joy_arrows = pressed ? s_joy_arrows | b : s_joy_arrows & ~b;
        joystick_update();
        return;
    }
    if (keypad_joystick(usage, pressed)) {
        return;
    }
    emu_mutex_lock(&s_key_lock);
    if (pressed) {
        if (s_held[usage].key) {
            emu_mutex_unlock(&s_key_lock);
            return;
        }
        cpc_kmap_t m = { 0, 0 };
        bool shift = (s_modifiers & ((1u << 1) | (1u << 5))) != 0;
        bool other = (s_modifiers & ((1u << 0) | (1u << 2) | (1u << 4) | (1u << 6))) != 0;
        if (shift && !other && usage < sizeof(shifted_to_cpc) / sizeof(shifted_to_cpc[0]) &&
            shifted_to_cpc[usage].key) {
            m = shifted_to_cpc[usage];
        } else if (usage < sizeof(usage_to_cpc) / sizeof(usage_to_cpc[0]) && usage_to_cpc[usage].key) {
            m = usage_to_cpc[usage];
        }
        if (!m.key) {
            emu_mutex_unlock(&s_key_lock);
            return;
        }
        s_held[usage] = m;
        if (m.mod == MOD_SHIFT) {
            s_force_shift++;
            sync_shift();
            cpc_key_ref(m.key & 0x7F, true);
        } else if (m.mod == MOD_PLAIN) {
            bool was_shift = s_cur_shift;
            s_suppress_shift++;
            sync_shift();
            if (was_shift) {
                /* CPC firmware debounces SHIFT release over ~2 scans */
                if (s_defer.active) {
                    if (s_defer.pressed_sent) {
                        cpc_key_ref(s_defer.key, false);
                    }
                    s_suppress_shift--;
                }
                s_defer.active = true;
                s_defer.pressed_sent = false;
                s_defer.released = false;
                s_defer.usage = usage;
                s_defer.key = m.key & 0x7F;
                s_defer.wait = 3;
                s_defer.hold = 2;
            } else {
                cpc_key_ref(m.key & 0x7F, true);
            }
        } else {
            cpc_key_ref(m.key & 0x7F, true);
        }
    } else {
        cpc_kmap_t m = s_held[usage];
        if (!m.key) {
            emu_mutex_unlock(&s_key_lock);
            return;
        }
        s_held[usage] = (cpc_kmap_t){ 0, 0 };
        if (s_defer.active && s_defer.usage == usage) {
            s_defer.released = true;
        } else {
            cpc_key_ref(m.key & 0x7F, false);
            if (m.mod == MOD_SHIFT) {
                s_force_shift--;
                sync_shift();
            } else if (m.mod == MOD_PLAIN) {
                s_suppress_shift--;
                sync_shift();
            }
        }
    }
    emu_mutex_unlock(&s_key_lock);
}

/* A Bluetooth mouse, and the touch screen as a touchpad (the runtime's:
 * its moves in the picture's pixels, mode 2's across, a count each)
 */
static void hid_mouse(int dx, int dy, uint8_t buttons)
{
    cpc_mouse(dx, dy, buttons);
}

/* ---- Setup screen choices ---- */

static int model_get(void)
{
    return settings.model;
}

static void model_set(int i)
{
    if (i >= 0 && i < CPC_MODEL_COUNT) {
        settings.model = i;
        settings_save();
    }
}

static const char *const crtc_names[] = { "Type 0", "Type 1", "Type 2", "" };

static int crtc_get(void)
{
    return settings.crtc <= 2 ? settings.crtc : 0;
}

static void crtc_set(int i)
{
    if (i >= 0 && i <= 2) {
        settings.crtc = (uint8_t)i;
        settings_save();
    }
}

static const emu_choice_t choices[] = {
    { "Model", model_names, model_get, model_set, false },
    { "CRTC", crtc_names, crtc_get, crtc_set, false },
};

/* ---- Disks and the cartridge slot ---- */

enum { DRIVE_A, DRIVE_B, DRIVE_CART, DRIVE_TAPE, DRIVES };

static const char *const extensions[] = { ".dsk", ".cpr", ".rom", ".cdt", ".tzx", NULL };
static const char *const cart_extensions[] = { ".cpr", ".rom", NULL };     /* in cpc/roms */
static const char *const drive_names[] = { "A:", "B:", "Cartridge", "Tape" };
static const disks_size_t sizes[] = {
    { 184320, "178 KB data format" },
    { 173056, "169 KB system format" },
};

static bool has_ext(const char *name, const char *ext)
{
    size_t n = strlen(name), e = strlen(ext);
    return n > e && strcasecmp(name + n - e, ext) == 0;
}

/* A cartridge in cpc/roms, not one of the machine's ROMs there */
static bool accepts(int drive, const char *name)
{
    if (drive == DRIVE_TAPE) {
        return has_ext(name, ".cdt") || has_ext(name, ".tzx");
    }
    if (drive != DRIVE_CART) {
        return has_ext(name, ".dsk");
    }
    const char *base = strrchr(name, '/');
    return (has_ext(name, ".cpr") || has_ext(name, ".rom")) && !rom_store_is_rom(base ? base + 1 : name);
}

static bool takes_blank(int drive)
{
    return drive != DRIVE_CART && drive != DRIVE_TAPE;
}

static bool insert(int drive, const char *path)
{
    if (!accepts(drive, path)) {
        return false;
    }
    if (drive == DRIVE_TAPE) {
        return cpc_tape_insert(path);
    }
    if (drive == DRIVE_CART) {
        if (!cpc_cart_insert(path)) {
            emu_set_message("Not a Plus cartridge (.CPR) or an expansion ROM (.ROM, type 0-2, up to 16 KB).");
            return false;
        }
        if (cpc_cart_is_plus() && !cpc_model_is_plus(cpc_model())) {
            emu_set_message("A Plus cartridge: it runs on the 464 Plus or 6128 Plus (the Model row).");
        }
        return true;
    }
    return cpc_disk_insert(drive, path);
}

static void eject(int drive)
{
    if (drive == DRIVE_TAPE) {
        cpc_tape_eject();
    } else if (drive == DRIVE_CART) {
        cpc_cart_eject();
    } else {
        cpc_disk_eject(drive);
    }
}

static const char *path(int drive)
{
    if (drive == DRIVE_TAPE) {
        return cpc_tape_path();
    }
    return drive == DRIVE_CART ? cpc_cart_path() : cpc_disk_path(drive);
}

static bool write_protected(int drive)
{
    return drive == DRIVE_CART || drive == DRIVE_TAPE || cpc_disk_write_protected(drive);
}

static const disks_config_t disks = {
    .folder = "cpc",
    .extensions = extensions,
    .cart_extensions = cart_extensions,
    .description = "Disks (.DSK), cartridges (.CPR), ROMs (.ROM)",
    .title = "Disks and cartridge",
    .button = "Disks",
    .nvs_namespace = "cpcdisks",
    .drives = DRIVES,
    .drive_names = drive_names,
    .new_prefix = "BLANK",
    .new_extension = ".dsk",
    .sizes = sizes,
    .size_count = sizeof(sizes) / sizeof(sizes[0]),
    .max_upload = 8 * 1024 * 1024,
    .insert = insert,
    .eject = eject,
    .path = path,
    .write_protected = write_protected,
    .create = cpc_disk_create,
    .accepts = accepts,
    .takes_blank = takes_blank,
};

/* Disk writes go back to their files from here (the stats thread), between
 * frames, once nothing has been written for a second; and at the end
 */
static void flush(void *arg)
{
    cpc_disk_flush();
}

static void shutdown(void)
{
    cpc_disk_flush();
}

static void every_second(void)
{
    static int dirty_for;
    if (cpc_disk_dirty()) {
        if (++dirty_for >= 2) {
            emu_paused(flush, NULL);
            dirty_for = 0;
        }
    } else {
        dirty_for = 0;
    }
}

/* ---- Status ----
 *
 * The web page's machine card: the state now, a short line a row. The
 * whole /api/status reply has 4 KB (esp32emu's STATUS_SIZE), these rows
 * at most ~1.8 KB of it (the 6128 Plus's longest case 1.76 KB): keep them
 * short (an & goes out as &amp;, a " as \").
 */

/* A colour as a swatch */
static size_t swatch(char *text, size_t size, uint32_t rgb)
{
    int n = snprintf(text, size, "<b style=\"background:#%06lx\">&nbsp;&nbsp;&nbsp;</b> ",
                     (unsigned long)(rgb & 0xFFFFFF));
    return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

/* The upper ROM selected now */
static void upper_rom_text(char *text, size_t size, const cpc_status_t *s)
{
    unsigned n = s->upper_rom;
    bool own = !cpc_cart_is_plus();             /* the system cartridge, not a game's */
    if (n < CPC_ROM_SLOTS && n != 7 && (s->expansion_roms & (1u << n)) && (n != 0 || !s->plus)) {
        snprintf(text, size, "ROM %u (expansion)", n);
    } else if (s->plus) {
        if (n & 0x80) {
            snprintf(text, size, "cartridge page %u", n & 31);
        } else {
            snprintf(text, size, "ROM %u = page %u%s", n, n == 7 ? 3 : 1, !own ? "" : n == 7 ? " (AMSDOS)" : " (BASIC)");
        }
    } else {
        snprintf(text, size, "ROM %u (%s)", n, n == 7 && s_cfg.amsdos ? "AMSDOS" : "BASIC");
    }
}

/* The AY's channels as they sound now (its clock 1 MHz) */
static void sound_text(char *text, size_t size, const cpc_status_t *s)
{
    cpc_sound_t snd;
    cpc_get_sound(&snd);
    const uint8_t *r = snd.reg;
    size_t n = 0;
    bool envelope = false;
    for (int c = 0; c < 3 && n < size; c++) {
        bool tone = !(r[7] & (1 << c)), noise = !(r[7] & (8 << c));
        unsigned volume = r[8 + c] & 31;
        if (volume == 0) {
            continue;
        }
        unsigned period = r[c * 2] | ((r[c * 2 + 1] & 15) << 8);
        char what[40];
        if (tone) {
            snprintf(what, sizeof(what), "%u Hz%s", 1000000u / (16 * (period ? period : 1)), noise ? " + noise" : "");
        } else {
            snprintf(what, sizeof(what), noise ? "noise" : "a fixed level");
        }
        char level[16];
        snprintf(level, sizeof(level), "volume %u", volume);
        n += snprintf(text + n, size - n, "%s%c %s, %s", n ? "; " : "", 'A' + c, what,
                      (volume & 16) ? "envelope" : level);
        envelope |= volume & 16;
    }
    if (n == 0) {
        n = snprintf(text, size, "Silent");
    }
    if (envelope && n < size) {
        /* one sweep of the envelope: 256 x its period in 1 MHz cycles */
        unsigned us = 256u * ((r[11] | (r[12] << 8)) ? (r[11] | (r[12] << 8)) : 1);
        n += snprintf(text + n, size - n, "; envelope shape %u, %u ms", r[13] & 15, (us + 500) / 1000);
    }
    if (s->dma && n < size) {
        snprintf(text + n, size - n, "; DMA%s%s%s on", (s->dma & 1) ? " 0" : "", (s->dma & 2) ? " 1" : "",
                 (s->dma & 4) ? " 2" : "");
    }
}

static void status(emu_json_t *j, int section)
{
    char text[256];
    if (section == EMU_STATUS_ROWS) {
        cpc_status_t s;
        cpc_get_status(&s);
        unsigned ram_kb = (unsigned)(s_cfg.ram_size / 1024);
        snprintf(text, sizeof(text), "%s: a Z80A at 4 MHz (IM %u, interrupts %s), %u KB RAM, %s, an AY-3-8912",
                 model_full[cpc_model()], s.im, s.ei ? "on" : "off", ram_kb,
                 s.plus ? "the ASIC" : "the Gate Array, a 6845 CRTC");
        emu_json_row(j, "System", text);

        /* the ROMs, and what's paged in at &0000 and &C000 */
        char low[40], high[48];
        if (s.rom_config & 0x04) {
            snprintf(low, sizeof(low), "RAM at &amp;0000");
        } else if (s.plus) {
            static const char *const at[4] = { "&amp;0000", "&amp;4000", "&amp;8000", "&amp;0000" };
            snprintf(low, sizeof(low), "page %u at %s", s.rmr2 & 7, at[(s.rmr2 >> 3) & 3]);
        } else {
            snprintf(low, sizeof(low), "the OS at &amp;0000");
        }
        if (s.rom_config & 0x08) {
            snprintf(high, sizeof(high), "RAM");
        } else {
            upper_rom_text(high, sizeof(high), &s);
        }
        snprintf(text, sizeof(text), "%s; now %s, %s at &amp;C000", s_rom_text, low, high);
        emu_json_row(j, "ROM", text);

        /* the 6128's RAM configurations (&7F00, %11bbbccc): which 16 KB block
         * at &0000, &4000, &8000, &C000 (4-7: the second 64 KB)
         */
        if (ram_kb > 64) {
            static const uint8_t map[8][4] = {
                { 0, 1, 2, 3 }, { 0, 1, 2, 7 }, { 4, 5, 6, 7 }, { 0, 3, 2, 7 },
                { 0, 4, 2, 3 }, { 0, 5, 2, 3 }, { 0, 6, 2, 3 }, { 0, 7, 2, 3 },
            };
            const uint8_t *m = map[s.ram_config & 7];
            snprintf(text, sizeof(text), "RAM configuration &amp;%02X: blocks %u, %u, %u, %u%s",
                     0xC0 | s.ram_config, m[0], m[1], m[2], m[3],
                     s.plus && s.asic_unlocked && (s.rmr2 & 0x18) == 0x18 ? "; the ASIC's registers at &amp;4000" : "");
        } else {
            snprintf(text, sizeof(text), "64 KB, no banking");
        }
        emu_json_row(j, "Memory", text);

        /* the CRTC: R1 characters of 2 bytes across (4, 8 or 16 pixels in
         * modes 0, 1, 2), R6 rows of R9 + 1 lines; R12/R13 the start
         */
        static const uint8_t pixels_per_char[4] = { 4, 8, 16, 4 };
        static const uint8_t colours[4] = { 16, 4, 2, 4 };
        unsigned mode = s.mode & 3;
        unsigned base = (s.crtc[12] & 0x30) << 10;
        unsigned start = base | (((s.crtc[12] & 3) << 8 | s.crtc[13]) << 1);
        unsigned end = base + ((s.crtc[12] & 0x0C) == 0x0C ? 0x7FFF : 0x3FFF);
        snprintf(text, sizeof(text), "Mode %u: %u × %u, %u colours; screen &amp;%04X-&amp;%04X from &amp;%04X",
                 mode, s.crtc[1] * pixels_per_char[mode], s.crtc[6] * ((s.crtc[9] & 31) + 1), colours[mode], base,
                 end & 0xFFFF, start & 0xFFFF);
        emu_json_row(j, "Screen", text);

        /* the pens the mode uses, then the border */
        static char swatches[1100];
        size_t n = (size_t)snprintf(swatches, sizeof(swatches), "Pens 0-%u: ", colours[mode] - 1);
        for (unsigned i = 0; i < colours[mode]; i++) {
            n += swatch(swatches + n, sizeof(swatches) - n, s.rgb[i]);
        }
        n += snprintf(swatches + n, sizeof(swatches) - n, "border: ");
        swatch(swatches + n, sizeof(swatches) - n, s.rgb[16]);
        emu_json_row(j, "Palette", swatches);

        if (s.plus) {
            if (!s.asic_unlocked) {
                snprintf(text, sizeof(text), "Locked (as the classic CPC)");
            } else {
                char split[48] = "";
                if (s.sssl) {
                    unsigned at = ((s.ssa & 0x3000) << 2) | ((s.ssa & 0x3FF) << 1);
                    snprintf(split, sizeof(split), ", split at line %u (&amp;%04X)", s.sssl, at);
                }
                char raster[40] = "";
                if (s.pri) {
                    snprintf(raster, sizeof(raster), ", raster interrupt at %u", s.pri);
                }
                snprintf(text, sizeof(text), "Unlocked; %u sprites%s, soft scroll %u, %u%s", s.sprites, split,
                         s.hscroll, s.vscroll, raster);
            }
            emu_json_row(j, "ASIC", text);
        }

        sound_text(text, sizeof(text), &s);
        emu_json_row(j, "Sound", text);
        emu_json_row(j, "Keyboard", "By position; Backspace DEL, Delete CLR, Insert or Alt COPY, "
                     "F1-F11 f1-f9 f0 f., keypad Enter ENTER");
        snprintf(text, sizeof(text), "%s, gamepads; a mouse: AMX, Symbiface II", s_arrows_joystick ?
                 "Keypad and cursor keys (0, 5, Alt fire; F12 off)" : "Keypad (0, 5 fire; F12: the cursor keys too)");
        emu_json_row(j, "Joystick", text);
        cpc_disk_status_t ds;
        cpc_disk_status(&ds);
        snprintf(text, sizeof(text), "uPD765: .DSK, extended .DSK (data, system, IBM formats)%s; slot: "
                 ".CPR, .ROM", ds.motor ? "; motor on" : "");
        emu_json_row(j, "Disks", text);
        return;
    }
    cpc_disk_status_t ds;
    cpc_disk_status(&ds);
    for (int d = 0; d < CPC_DRIVES; d++) {
        const char *name = disks_name(d);
        snprintf(text, sizeof(text), "track %u", ds.track[d]);
        uint64_t free_bytes = 0, size = 0;
        cpc_disk_space(d, &free_bytes, &size);
        emu_json_drive_space(j, drive_names[d], name, cpc_disk_write_protected(d), ds.light == d,
                             ds.reads[d], ds.writes[d], name ? text : NULL, free_bytes, size);
    }
    const char *cart = disks_name(DRIVE_CART);
    snprintf(text, sizeof(text), "%s%s", cpc_cart_info(),
             cpc_cart_is_plus() && !cpc_model_is_plus(cpc_model()) ? " (needs a Plus)" : "");
    emu_json_drive(j, drive_names[DRIVE_CART], cart, true, false, 0, 0, cart ? text : NULL);
    const char *tape = disks_name(DRIVE_TAPE);
    emu_json_drive(j, drive_names[DRIVE_TAPE], tape, true, cpc_tape_playing(), 0, 0,
                   tape ? (cpc_tape_playing() ? "playing" : "stopped") : NULL);
}

/* ---- Console ---- */

static void console_info(char *buf, size_t len)
{
    cpc_status_t s;
    cpc_get_status(&s);
    snprintf(buf, len, "frames %lu PC &%04X mode %d%s", (unsigned long)s.frames, s.pc, s.mode,
             s.plus ? (s.asic_unlocked ? " ASIC" : " plus") : "");
}

/*   k <n>              tap CPC key number n (line * 8 + bit, e.g. 18 RETURN)
 *   K <n> <0|1>        key n down (1) or up (0)
 *   T <text>           type text (\n is RETURN)
 *   j <bits>           joystick 0 (1 up 2 down 4 left 8 right 16 fire 32 fire 1)
 *   m <dx> <dy> <btn>  mouse
 *   R <model>          restart as model 0 464, 1 664, 2 6128, 3 464 Plus, 4 6128 Plus
 */
static bool console_command(const char *line)
{
    switch (line[0]) {
    case 'k': {
        unsigned key = strtoul(line + 1, NULL, 10);
        cpc_key(key, true);
        usleep((80) * 1000);
        cpc_key(key, false);
        return true;
    }
    case 'K': {
        unsigned key = 0, down = 0;
        if (sscanf(line + 1, "%u %u", &key, &down) == 2) {
            cpc_key(key, down);
        }
        return true;
    }
    case 'T': {
        char text[200];
        const char *s = line + 1;
        while (*s == ' ') {
            s++;
        }
        size_t n = 0;
        for (; *s && n < sizeof(text) - 1; s++) {
            if (s[0] == '\\' && s[1] == 'n') {
                text[n++] = '\n';
                s++;
            } else {
                text[n++] = *s;
            }
        }
        text[n] = 0;
        cpc_type(text);
        return true;
    }
    case 'j':
        cpc_joystick(strtoul(line + 1, NULL, 0));
        return true;
    case 'm': {
        int dx = 0, dy = 0, button = 0;
        sscanf(line + 1, "%d %d %d", &dx, &dy, &button);
        cpc_mouse(dx, dy, button);
        return true;
    }
    case 'R': {
        int model = 0;
        if (sscanf(line + 1, "%d", &model) == 1 && model >= 0 && model < CPC_MODEL_COUNT) {
            settings.model = model;
            settings_save();
            emu_restart();
        }
        return true;
    }
    default:
        return false;
    }
}

/* ---- The machine ---- */

static const emu_machine_t machine = {
    .name = "Amstrad CPC",
    .short_name = "CPC",
    .view_width = CPC_SCREEN_WIDTH,     /* 768 x 300, every line twice: 768 x 600 */
    .scale = EMU_SCALE_NEAREST,
    .reserve_memory = reserve_memory,
    .storage = storage,
    .start = start,
    .reset = cpc_reset,
    .run_frame = run_frame,
    .screen_mode = screen_mode,
    .screen_signature = cpc_screen_signature,
    .render_line = cpc_render_line_rgb565,
    .audio_hz = CPC_AUDIO_HZ,
    .audio_enable = cpc_audio_enable,
    .audio_render = cpc_audio_render,
    .audio_pending = cpc_audio_pending,
    .hid_key = hid_key,
    .hid_mouse = hid_mouse,
    .gamepad = gamepad,
    .touchpad = hid_mouse,
    .choices = choices,
    .choice_count = 1,
    .disks = &disks,
    .status = status,
    .console_info = console_info,
    .console_command = console_command,
    .typing = cpc_typing,
    .every_second = every_second,
    .shutdown = shutdown,
};

int main(int argc, char **argv)
{
    return emu_main(&machine, argc, argv);
}
