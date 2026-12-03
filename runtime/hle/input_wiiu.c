// nn::hid HLE for Wii U: polls Wii U GamePad (VPAD) AND Wii U Pro / Classic Controller (KPAD) simultaneously.
// Maps GamePad buttons, sticks, 1280x720 calibrated touch screen, 6-axis gyro/accel, and rumble to Horizon HID.
// 100% Big-Endian safe guest struct serialization.
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __WIIU__
#include <vpad/input.h>
#include <padscore/kpad.h>
#include <padscore/wpad.h>
#endif

#include "acnh_bot.h"
#include "cpu.h"
#include "guest_mem.h"
#include "hle_registry.h"
#include "rt.h"
#include "wiiu_platform.h"

// Switch Npad button bit positions
enum {
    NX_BTN_A      = 0,
    NX_BTN_B      = 1,
    NX_BTN_X      = 2,
    NX_BTN_Y      = 3,
    NX_BTN_LSTICK = 4,
    NX_BTN_RSTICK = 5,
    NX_BTN_L      = 6,
    NX_BTN_R      = 7,
    NX_BTN_ZL     = 8,
    NX_BTN_ZR     = 9,
    NX_BTN_PLUS   = 10,
    NX_BTN_MINUS  = 11,
    NX_BTN_LEFT   = 12,
    NX_BTN_UP     = 13,
    NX_BTN_RIGHT  = 14,
    NX_BTN_DOWN   = 15,
};

#define NPAD_ID_NO1      0x00u
#define NPAD_ID_HANDHELD 0x20u

typedef struct {
    uint64_t buttons;
    int32_t  lx, ly, rx, ry;
    bool     touch_down;
    int32_t  touch_x, touch_y; // 0..1279, 0..719 (Switch 720p touch space)
    float    accel_x, accel_y, accel_z;
    float    gyro_x, gyro_y, gyro_z;
    float    angle_x, angle_y, angle_z;
    bool     pro_connected;
    int      pro_chan;
} WiiuPadSnapshot;

static WiiuPadSnapshot g_pad;
static WiiuPadSnapshot g_vpad_cache;
static WiiuPadSnapshot g_kpad_cache;
static bool            g_vpad_valid;
static bool            g_kpad_valid;
static WiiuMutex      *g_pad_lock;
static WiiuMutex      *g_poll_lock;
static int64_t         g_npad_sampling;
static int64_t         g_touch_sampling;
static int64_t         g_sixaxis_sampling;
static int64_t         g_other_sampling;
static bool            g_hid_hw_inited;
static uint64_t        g_last_poll_ns;
static uint64_t        g_last_kpad_scan_ns;

// Rumble state
static WiiuRumbleValue g_rumble_vals[2];
static bool            g_rumble_allowed = true;
static bool            g_rumble_motor_on;
static int             g_last_rumble_duty = -1;
static uint64_t        g_last_rumble_ns;

static void ensure_pad_init(void) {
    if (!g_pad_lock) g_pad_lock = wiiu_mutex_create();
    if (!g_poll_lock) g_poll_lock = wiiu_mutex_create();
    if (g_hid_hw_inited) return;
    g_hid_hw_inited = true;
    g_vpad_cache.accel_y = -1.0f;
    g_pad.accel_y = -1.0f;
#ifdef __WIIU__
    VPADInit();
    KPADInit();
    WPADEnableURCC(TRUE);
#endif
    LOG("[hid] Wii U VPAD + KPAD (Pro Controller) initialized\n");
    acnh_bot_init();
}

static int32_t float_to_stick(float v) {
    if (!isfinite(v)) return 0;
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;
    int32_t s = (int32_t)(v * 32767.0f);
    if (s > 32767) s = 32767;
    if (s < -32767) s = -32767;
    return s;
}

static void apply_stick_deadzone(float x, float y, int32_t *out_x, int32_t *out_y) {
    if (!isfinite(x) || !isfinite(y)) {
        *out_x = 0;
        *out_y = 0;
        return;
    }
    const float dz = 0.08f;
    float mag = sqrtf(x * x + y * y);
    if (!isfinite(mag) || mag < dz) {
        *out_x = 0;
        *out_y = 0;
        return;
    }
    float scale = (mag - dz) / (1.0f - dz);
    if (scale > 1.0f) scale = 1.0f;
    *out_x = float_to_stick((x / mag) * scale);
    *out_y = float_to_stick((y / mag) * scale);
}

static int32_t pick_stick(int32_t a, int32_t b) {
    int32_t aa = a < 0 ? -a : a;
    int32_t bb = b < 0 ? -b : b;
    return bb > aa ? b : a;
}

static void apply_rumble_hw(void) {
#ifdef __WIIU__
    float mag = 0.0f;
    if (g_rumble_allowed) {
        for (int i = 0; i < 2; i++) {
            if (g_rumble_vals[i].low_amp > mag) mag = g_rumble_vals[i].low_amp;
            if (g_rumble_vals[i].high_amp > mag) mag = g_rumble_vals[i].high_amp;
        }
    }
    bool want = mag > 0.08f;
    uint64_t now = wiiu_time_ns();
    if (want) {
        int duty = (int)(mag * 120.0f + 0.5f);
        if (duty < 1) duty = 1;
        if (duty > 120) duty = 120;
        // Throttle motor control updates (only resend on duty change or every 100 ms while running)
        // VPADControlMotor length is in BITS (120 bits = 15 bytes = 1 second @ 120 Hz).
        if (!g_rumble_motor_on || duty != g_last_rumble_duty || (now - g_last_rumble_ns) >= 100000000ull) {
            static uint8_t pattern[15];
            memset(pattern, 0, sizeof pattern);
            int acc = 0;
            for (int bit = 0; bit < 120; bit++) {
                acc += duty;
                if (acc >= 120) {
                    acc -= 120;
                    pattern[bit >> 3] |= (uint8_t)(1u << (bit & 7));
                }
            }
            VPADControlMotor(VPAD_CHAN_0, pattern, 120);
            if (g_pad.pro_connected && g_pad.pro_chan >= 0) {
                WPADControlMotor((WPADChan)g_pad.pro_chan, TRUE);
            }
            g_rumble_motor_on = true;
            g_last_rumble_duty = duty;
            g_last_rumble_ns = now;
        }
    } else if (g_rumble_motor_on) {
        VPADStopMotor(VPAD_CHAN_0);
        if (g_pad.pro_connected && g_pad.pro_chan >= 0) {
            WPADControlMotor((WPADChan)g_pad.pro_chan, FALSE);
        }
        g_rumble_motor_on = false;
        g_last_rumble_duty = 0;
        g_last_rumble_ns = now;
    }
#endif
}

void wiiu_input_poll(void) {
    ensure_pad_init();
#ifdef __WIIU__
    wiiu_mutex_lock(g_poll_lock);

    // 1. Poll Wii U GamePad (VPAD_CHAN_0), retaining prior state on NO_SAMPLES / BUSY
    VPADStatus vpad;
    VPADReadError verr = VPAD_READ_NO_SAMPLES;
    int32_t vcnt = VPADRead(VPAD_CHAN_0, &vpad, 1, &verr);
    if (vcnt > 0 && verr == VPAD_READ_SUCCESS) {
        WiiuPadSnapshot vp;
        memset(&vp, 0, sizeof vp);
        uint32_t h = vpad.hold;
        if (h & VPAD_BUTTON_A)       vp.buttons |= 1ull << NX_BTN_A;
        if (h & VPAD_BUTTON_B)       vp.buttons |= 1ull << NX_BTN_B;
        if (h & VPAD_BUTTON_X)       vp.buttons |= 1ull << NX_BTN_X;
        if (h & VPAD_BUTTON_Y)       vp.buttons |= 1ull << NX_BTN_Y;
        if (h & VPAD_BUTTON_STICK_L) vp.buttons |= 1ull << NX_BTN_LSTICK;
        if (h & VPAD_BUTTON_STICK_R) vp.buttons |= 1ull << NX_BTN_RSTICK;
        if (h & VPAD_BUTTON_L)       vp.buttons |= 1ull << NX_BTN_L;
        if (h & VPAD_BUTTON_R)       vp.buttons |= 1ull << NX_BTN_R;
        if (h & VPAD_BUTTON_ZL)      vp.buttons |= 1ull << NX_BTN_ZL;
        if (h & VPAD_BUTTON_ZR)      vp.buttons |= 1ull << NX_BTN_ZR;
        if (h & VPAD_BUTTON_PLUS)    vp.buttons |= 1ull << NX_BTN_PLUS;
        if (h & VPAD_BUTTON_MINUS)   vp.buttons |= 1ull << NX_BTN_MINUS;
        if (h & VPAD_BUTTON_LEFT)    vp.buttons |= 1ull << NX_BTN_LEFT;
        if (h & VPAD_BUTTON_UP)      vp.buttons |= 1ull << NX_BTN_UP;
        if (h & VPAD_BUTTON_RIGHT)   vp.buttons |= 1ull << NX_BTN_RIGHT;
        if (h & VPAD_BUTTON_DOWN)    vp.buttons |= 1ull << NX_BTN_DOWN;

        apply_stick_deadzone(vpad.leftStick.x, vpad.leftStick.y, &vp.lx, &vp.ly);
        apply_stick_deadzone(vpad.rightStick.x, vpad.rightStick.y, &vp.rx, &vp.ry);

        // Calibrated GamePad touch screen -> Switch 1280x720 touch coordinates
        if (vpad.tpNormal.touched && vpad.tpNormal.validity == VPAD_VALID) {
            VPADTouchData cal;
            memset(&cal, 0, sizeof cal);
            VPADGetTPCalibratedPointEx(VPAD_CHAN_0, VPAD_TP_1280X720, &cal, &vpad.tpNormal);
            vp.touch_down = true;
            vp.touch_x = (int32_t)cal.x;
            vp.touch_y = (int32_t)cal.y;
            if (vp.touch_x < 0) vp.touch_x = 0;
            if (vp.touch_x > 1279) vp.touch_x = 1279;
            if (vp.touch_y < 0) vp.touch_y = 0;
            if (vp.touch_y > 719) vp.touch_y = 719;
        }

        // GamePad 6-axis sensor (accelerometer + gyro + integrated angle)
        vp.accel_x = vpad.accelorometer.acc.x;
        vp.accel_y = vpad.accelorometer.acc.y;
        vp.accel_z = vpad.accelorometer.acc.z;
        vp.gyro_x  = vpad.gyro.x;
        vp.gyro_y  = vpad.gyro.y;
        vp.gyro_z  = vpad.gyro.z;
        vp.angle_x = vpad.angle.x;
        vp.angle_y = vpad.angle.y;
        vp.angle_z = vpad.angle.z;
        g_vpad_cache = vp;
        g_vpad_valid = true;
        if (vp.buttons != 0ull || vp.lx != 0 || vp.ly != 0 || vp.rx != 0 || vp.ry != 0 || vp.touch_down) {
            static uint32_t s_vpad_nz_logs = 0u;
            if (s_vpad_nz_logs < 4u) {
                s_vpad_nz_logs++;
                LOG("[hid/vpad] non-zero #%u btn=0x%llx L=(%d,%d) R=(%d,%d) touch=%d(%d,%d)\n",
                    (unsigned)s_vpad_nz_logs, (unsigned long long)vp.buttons,
                    (int)vp.lx, (int)vp.ly, (int)vp.rx, (int)vp.ry,
                    vp.touch_down ? 1 : 0, (int)vp.touch_x, (int)vp.touch_y);
            }
        }
    } else if (verr == VPAD_READ_INVALID_CONTROLLER) {
        memset(&g_vpad_cache, 0, sizeof g_vpad_cache);
        g_vpad_cache.accel_y = -1.0f;
        g_vpad_valid = false;
    }

    // 2. Simultaneously poll Wii U Pro Controller & Classic Controller (KPAD channels 0..3),
    // retaining cached state on KPAD_ERROR_NO_SAMPLES / KPAD_ERROR_BUSY.
    // When no KPAD controller is connected, throttle channel scanning to once every 100 ms.
    uint64_t poll_now_ns = wiiu_time_ns();
    if (g_kpad_valid || g_last_kpad_scan_ns == 0ull ||
        (poll_now_ns - g_last_kpad_scan_ns) >= 100000000ull) {
        g_last_kpad_scan_ns = poll_now_ns;
        bool any_kpad_connected = false;
        for (int ch = 0; ch < 4; ch++) {
            KPADStatus kpad;
            KPADError kerr = KPAD_ERROR_NO_SAMPLES;
            uint32_t kcnt = KPADReadEx((KPADChan)ch, &kpad, 1, &kerr);
            if (kerr == KPAD_ERROR_NO_SAMPLES || kerr == KPAD_ERROR_BUSY) {
                if (g_kpad_valid && g_kpad_cache.pro_chan == ch) {
                    any_kpad_connected = true;
                    break;
                }
                continue;
            }
            if (kcnt == 0 || kerr != KPAD_ERROR_OK) continue;

            if (kpad.extensionType == WPAD_EXT_PRO_CONTROLLER) {
                WiiuPadSnapshot kp;
                memset(&kp, 0, sizeof kp);
                uint32_t h = kpad.pro.hold;
                kp.pro_connected = true;
                kp.pro_chan = ch;
                if (h & WPAD_PRO_BUTTON_A)       kp.buttons |= 1ull << NX_BTN_A;
                if (h & WPAD_PRO_BUTTON_B)       kp.buttons |= 1ull << NX_BTN_B;
                if (h & WPAD_PRO_BUTTON_X)       kp.buttons |= 1ull << NX_BTN_X;
                if (h & WPAD_PRO_BUTTON_Y)       kp.buttons |= 1ull << NX_BTN_Y;
                if (h & WPAD_PRO_BUTTON_STICK_L) kp.buttons |= 1ull << NX_BTN_LSTICK;
                if (h & WPAD_PRO_BUTTON_STICK_R) kp.buttons |= 1ull << NX_BTN_RSTICK;
                if (h & WPAD_PRO_BUTTON_L)       kp.buttons |= 1ull << NX_BTN_L;
                if (h & WPAD_PRO_BUTTON_R)       kp.buttons |= 1ull << NX_BTN_R;
                if (h & WPAD_PRO_BUTTON_ZL)      kp.buttons |= 1ull << NX_BTN_ZL;
                if (h & WPAD_PRO_BUTTON_ZR)      kp.buttons |= 1ull << NX_BTN_ZR;
                if (h & WPAD_PRO_BUTTON_PLUS)    kp.buttons |= 1ull << NX_BTN_PLUS;
                if (h & WPAD_PRO_BUTTON_MINUS)   kp.buttons |= 1ull << NX_BTN_MINUS;
                if (h & WPAD_PRO_BUTTON_LEFT)    kp.buttons |= 1ull << NX_BTN_LEFT;
                if (h & WPAD_PRO_BUTTON_UP)      kp.buttons |= 1ull << NX_BTN_UP;
                if (h & WPAD_PRO_BUTTON_RIGHT)   kp.buttons |= 1ull << NX_BTN_RIGHT;
                if (h & WPAD_PRO_BUTTON_DOWN)    kp.buttons |= 1ull << NX_BTN_DOWN;

                apply_stick_deadzone(kpad.pro.leftStick.x, kpad.pro.leftStick.y, &kp.lx, &kp.ly);
                apply_stick_deadzone(kpad.pro.rightStick.x, kpad.pro.rightStick.y, &kp.rx, &kp.ry);
                g_kpad_cache = kp;
                g_kpad_valid = true;
                any_kpad_connected = true;
                break;
            } else if (kpad.extensionType == WPAD_EXT_CLASSIC ||
                       kpad.extensionType == WPAD_EXT_MPLUS_CLASSIC) {
                WiiuPadSnapshot kp;
                memset(&kp, 0, sizeof kp);
                uint32_t h = kpad.classic.hold;
                kp.pro_connected = false;
                kp.pro_chan = ch;
                if (h & WPAD_CLASSIC_BUTTON_A)     kp.buttons |= 1ull << NX_BTN_A;
                if (h & WPAD_CLASSIC_BUTTON_B)     kp.buttons |= 1ull << NX_BTN_B;
                if (h & WPAD_CLASSIC_BUTTON_X)     kp.buttons |= 1ull << NX_BTN_X;
                if (h & WPAD_CLASSIC_BUTTON_Y)     kp.buttons |= 1ull << NX_BTN_Y;
                if (h & WPAD_CLASSIC_BUTTON_L)     kp.buttons |= 1ull << NX_BTN_L;
                if (h & WPAD_CLASSIC_BUTTON_R)     kp.buttons |= 1ull << NX_BTN_R;
                if (h & WPAD_CLASSIC_BUTTON_ZL)    kp.buttons |= 1ull << NX_BTN_ZL;
                if (h & WPAD_CLASSIC_BUTTON_ZR)    kp.buttons |= 1ull << NX_BTN_ZR;
                if (h & WPAD_CLASSIC_BUTTON_PLUS)  kp.buttons |= 1ull << NX_BTN_PLUS;
                if (h & WPAD_CLASSIC_BUTTON_MINUS) kp.buttons |= 1ull << NX_BTN_MINUS;
                if (h & WPAD_CLASSIC_BUTTON_LEFT)  kp.buttons |= 1ull << NX_BTN_LEFT;
                if (h & WPAD_CLASSIC_BUTTON_UP)    kp.buttons |= 1ull << NX_BTN_UP;
                if (h & WPAD_CLASSIC_BUTTON_RIGHT) kp.buttons |= 1ull << NX_BTN_RIGHT;
                if (h & WPAD_CLASSIC_BUTTON_DOWN)  kp.buttons |= 1ull << NX_BTN_DOWN;

                apply_stick_deadzone(kpad.classic.leftStick.x, kpad.classic.leftStick.y, &kp.lx, &kp.ly);
                apply_stick_deadzone(kpad.classic.rightStick.x, kpad.classic.rightStick.y, &kp.rx, &kp.ry);
                g_kpad_cache = kp;
                g_kpad_valid = true;
                any_kpad_connected = true;
                break;
            }
        }
        if (!any_kpad_connected && g_kpad_valid) {
            memset(&g_kpad_cache, 0, sizeof g_kpad_cache);
            g_kpad_cache.pro_chan = -1;
            g_kpad_valid = false;
        }
    }

    // Merge GamePad + Pro/Classic into unified Player 1 snapshot
    WiiuPadSnapshot merged = g_vpad_cache;
    if (g_kpad_valid) {
        merged.buttons |= g_kpad_cache.buttons;
        merged.lx = pick_stick(merged.lx, g_kpad_cache.lx);
        merged.ly = pick_stick(merged.ly, g_kpad_cache.ly);
        merged.rx = pick_stick(merged.rx, g_kpad_cache.rx);
        merged.ry = pick_stick(merged.ry, g_kpad_cache.ry);
        merged.pro_connected = g_kpad_cache.pro_connected;
        merged.pro_chan = g_kpad_cache.pro_chan;
    } else {
        merged.pro_connected = false;
        merged.pro_chan = -1;
    }

    wiiu_mutex_lock(g_pad_lock);
    g_pad = merged;
    g_last_poll_ns = wiiu_time_ns();
    apply_rumble_hw();
    wiiu_mutex_unlock(g_pad_lock);

    wiiu_mutex_unlock(g_poll_lock);
#endif
}

static void poll_if_stale(void) {
    ensure_pad_init();
    uint64_t now = wiiu_time_ns();
    wiiu_mutex_lock(g_pad_lock);
    bool stale = (now - g_last_poll_ns >= 4000000ull);
    if (stale) g_last_poll_ns = now;
    wiiu_mutex_unlock(g_pad_lock);
    if (stale) {
        wiiu_input_poll();
    }
}

uint64_t wiiu_input_buttons_now(void) {
    poll_if_stale();
    if (!g_pad_lock) return 0;
    wiiu_mutex_lock(g_pad_lock);
    uint64_t b = g_pad.buttons;
    wiiu_mutex_unlock(g_pad_lock);
    acnh_bot_apply_npad(&b, NULL, NULL, NULL, NULL);
    return b;
}

// ---- Vibration helpers (shared with hid IPC service)
int wiiu_rumble_side(uint32_t h) {
    if ((h & ~1u) == 0x03000000u) return (int)(h & 1u);
    if ((h & 0xFF00FF00u) == 0 && (h & 0xFFu) >= 1 && (h & 0xFFu) <= 5 && ((h >> 16) & 0xFFu) <= 1) {
        return (int)((h >> 16) & 1u);
    }
    return -1;
}

void wiiu_rumble_send(uint32_t handle, const WiiuRumbleValue *val) {
    ensure_pad_init();
    int side = wiiu_rumble_side(handle);
    if (side < 0 || !val) return;
    wiiu_mutex_lock(g_pad_lock);
    if (g_rumble_allowed) {
        g_rumble_vals[side] = *val;
        apply_rumble_hw();
    }
    wiiu_mutex_unlock(g_pad_lock);
}

WiiuRumbleValue wiiu_rumble_get(uint32_t handle) {
    WiiuRumbleValue v = {0.0f, 160.0f, 0.0f, 320.0f};
    if (!g_pad_lock) return v;
    int side = wiiu_rumble_side(handle);
    wiiu_mutex_lock(g_pad_lock);
    if (side >= 0 && g_rumble_allowed) v = g_rumble_vals[side];
    wiiu_mutex_unlock(g_pad_lock);
    return v;
}

void wiiu_rumble_permit(bool allowed) {
    ensure_pad_init();
    wiiu_mutex_lock(g_pad_lock);
    g_rumble_allowed = allowed;
    if (!allowed) memset(g_rumble_vals, 0, sizeof g_rumble_vals);
    apply_rumble_hw();
    wiiu_mutex_unlock(g_pad_lock);
}

bool wiiu_rumble_permitted(void) {
    if (!g_pad_lock) return true;
    wiiu_mutex_lock(g_pad_lock);
    bool a = g_rumble_allowed;
    wiiu_mutex_unlock(g_pad_lock);
    return a;
}

// ============================================================================
// nn::hid HLE functions
// ============================================================================

static void hle_hid_init_npad(Cpu *c) {
    (void)c;
    ensure_pad_init();
}

static void hle_hid_init_touch(Cpu *c) {
    (void)c;
    ensure_pad_init();
}

// NpadStyleSet: bit 0 = FullKey, bit 1 = Handheld, bit 2 = JoyDual, bit 3 = JoyLeft, bit 4 = JoyRight.
// Expose ONLY Handheld (id 0x20 -> style 2) with merged GamePad + Pro/Classic input so ACNH
// never sees duplicate button presses across both Handheld (0x20) and No1 (0x00).
static void hle_hid_style_set(Cpu *c) {
    uint32_t id = c->x[0] ? g_ld32(c->x[0]) : 0;
    if (id == NPAD_ID_HANDHELD) {
        c->x[0] = 2u; // NpadStyleHandheld
    } else {
        c->x[0] = 0u;
    }
}

static void hle_hid_joy_assignment(Cpu *c) {
    (void)c;
    c->x[0] = 0u; // NpadJoyAssignmentMode_Dual
}

static void fill_npad_state(uint64_t out_ga, uint32_t id) {
    if (!out_ga) return;
    poll_if_stale();
    g_zero(out_ga, 0x28);
    g_st64(out_ga + 0x00, (uint64_t)(++g_npad_sampling));
    if (id != NPAD_ID_HANDHELD) return;

    wiiu_mutex_lock(g_pad_lock);
    uint64_t b = g_pad.buttons;
    int32_t lx = g_pad.lx, ly = g_pad.ly;
    int32_t rx = g_pad.rx, ry = g_pad.ry;
    wiiu_mutex_unlock(g_pad_lock);
    acnh_bot_apply_npad(&b, &lx, &ly, &rx, &ry);
    if (acnh_bot_enabled() && (b != 0 || lx != 0 || ly != 0)) {
        static uint32_t s_bot_hid_log = 0;
        if (s_bot_hid_log < 10u) {
            s_bot_hid_log++;
            LOG("[bot-hid] delivered npad id=0x%x btn=0x%llx stick=(%d,%d)\n",
                (unsigned)id, (unsigned long long)b, (int)lx, (int)ly);
        }
    }

    // Virtual stick-direction button bits (16..23)
    if (lx < -16000) b |= 1ull << 16;
    if (ly >  16000) b |= 1ull << 17;
    if (lx >  16000) b |= 1ull << 18;
    if (ly < -16000) b |= 1ull << 19;
    if (rx < -16000) b |= 1ull << 20;
    if (ry >  16000) b |= 1ull << 21;
    if (rx >  16000) b |= 1ull << 22;
    if (ry < -16000) b |= 1ull << 23;

    g_st64(out_ga + 0x08, b);
    g_st32(out_ga + 0x10, (uint32_t)lx);
    g_st32(out_ga + 0x14, (uint32_t)ly);
    g_st32(out_ga + 0x18, (uint32_t)rx);
    g_st32(out_ga + 0x1C, (uint32_t)ry);
    g_st32(out_ga + 0x20, 1u); // NpadAttribute::IsConnected
}

static void hle_hid_get_npad_state(Cpu *c) {
    uint64_t out_ga = c->x[0];
    uint32_t id = c->x[1] ? g_ld32(c->x[1]) : 0;
    fill_npad_state(out_ga, id);
}

static void hle_hid_get_npad_states(Cpu *c) {
    uint64_t out_ga = c->x[0];
    int32_t count = (int32_t)c->x[1];
    if (count < 1 || !out_ga) {
        c->x[0] = 0;
        return;
    }
    uint32_t id = c->x[2] ? g_ld32(c->x[2]) : 0;
    fill_npad_state(out_ga, id);
    c->x[0] = 1;
}

static void hle_hid_controller_color(Cpu *c) {
    static const uint8_t color[8] = {0x2D, 0x2D, 0x2D, 0xFF, 0xE6, 0xE6, 0xE6, 0xFF};
    if (c->x[0]) g_write(c->x[0], color, 8);
    if (c->x[1]) g_write(c->x[1], color, 8);
    c->x[0] = RES_OK;
}

static void hle_hid_bind_style_event(Cpu *c) {
    uint32_t ev = hle_event_create(true);
    uint64_t sys_ev = c->x[1];
    uint64_t clear_mode = c->x[2];
    uint64_t attach_fn = guest_sym("_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE");
    if (attach_fn && sys_ev) {
        c->x[0] = sys_ev;
        c->x[1] = ev;
        c->x[2] = 0;
        c->x[3] = clear_mode;
        guest_call(c, attach_fn);
    }
}

// TouchScreenState<N> layout (0x10 + 0x28 * N bytes):
//   0x00: int64 sampling_number
//   0x08: int32 count
//   0x0C: int32 reserved
//   0x10 + i*0x28: TouchState {
//     0x00: int64 delta_time_ns
//     0x08: uint32 attributes
//     0x0C: int32 finger_id
//     0x10: int32 x (0..1279)
//     0x14: int32 y (0..719)
//     0x18: int32 diameter_x
//     0x1C: int32 diameter_y
//     0x20: int32 rotation_angle
//     0x24: int32 reserved
//   }
static bool     g_prev_touch_down;
static uint32_t g_touch_finger_id;

static void fill_touch_state(uint64_t out_ga, int max_touches) {
    if (!out_ga || max_touches <= 0) return;
    poll_if_stale();
    g_zero(out_ga, (size_t)(0x10 + 0x28 * max_touches));
    g_st64(out_ga + 0x00, (uint64_t)(++g_touch_sampling));

    wiiu_mutex_lock(g_pad_lock);
    bool down = g_pad.touch_down;
    int32_t tx = g_pad.touch_x;
    int32_t ty = g_pad.touch_y;
    wiiu_mutex_unlock(g_pad_lock);
    acnh_bot_apply_touch(&down, &tx, &ty);

    uint32_t attrs = 0u;
    if (down && !g_prev_touch_down) {
        g_touch_finger_id++;
        attrs = 1u; // TouchAttribute::Start
    }
    g_prev_touch_down = down;

    if (down) {
        g_st32(out_ga + 0x08, 1u); // count = 1
        uint64_t t0 = out_ga + 0x10;
        g_st64(t0 + 0x00, 16666667ull);
        g_st32(t0 + 0x08, attrs);  // attributes (TouchAttribute::Start on rising edge)
        g_st32(t0 + 0x0C, g_touch_finger_id);
        g_st32(t0 + 0x10, (uint32_t)tx);
        g_st32(t0 + 0x14, (uint32_t)ty);
        g_st32(t0 + 0x18, 24u);    // diameter_x
        g_st32(t0 + 0x1C, 24u);    // diameter_y
        g_st32(t0 + 0x20, 0u);     // rotation_angle
    }
}

static void hle_hid_touch_state1(Cpu *c) {
    fill_touch_state(c->x[0], 1);
}

static void hle_hid_touch_states16(Cpu *c) {
    int32_t count = (int32_t)c->x[1];
    if (count < 1 || !c->x[0]) {
        c->x[0] = 0;
        return;
    }
    fill_touch_state(c->x[0], 16);
    c->x[0] = 1;
}

static void hle_hid_keyboard_state(Cpu *c) {
    if (!c->x[0]) return;
    g_zero(c->x[0], 0x30);
    g_st64(c->x[0], (uint64_t)(++g_other_sampling));
}

static void hle_hid_mouse_states(Cpu *c) {
    int32_t count = (int32_t)c->x[1];
    if (count < 1 || !c->x[0]) {
        c->x[0] = 0;
        return;
    }
    g_zero(c->x[0], 0x28);
    g_st64(c->x[0], (uint64_t)(++g_other_sampling));
    c->x[0] = 1;
}

static void hle_hid_debug_pad_state(Cpu *c) {
    if (!c->x[0]) return;
    g_zero(c->x[0], 0x20);
    g_st64(c->x[0], (uint64_t)(++g_other_sampling));
}

// SixAxisSensorState (0x60 bytes):
//   0x00: delta_time (i64)
//   0x08: sampling_number (i64)
//   0x10: acceleration (float3)
//   0x1C: angular_velocity (float3)
//   0x28: angle (float3)
//   0x34: direction (3x3 float identity matrix)
//   0x58: attributes (u32: bit 0 = IsConnected)
static void hle_hid_sixaxis_handles(Cpu *c) {
    uint64_t out_ga = c->x[0];
    int32_t max_n = (int32_t)c->x[1];
    uint32_t id = c->x[2] ? g_ld32(c->x[2]) : 0;
    int32_t n = max_n >= 1 ? 1 : 0;
    if (out_ga && n > 0) {
        g_st32(out_ga, 1u | ((id & 0xFFu) << 8));
    }
    c->x[0] = (uint64_t)(uint32_t)n;
}

static void hle_hid_sixaxis_start_stop(Cpu *c) { (void)c; }

static void hle_hid_sixaxis_states(Cpu *c) {
    uint64_t out_ga = c->x[0];
    int32_t count = (int32_t)c->x[1];
    if (!out_ga || count < 1) {
        c->x[0] = 0;
        return;
    }
    poll_if_stale();
    g_zero(out_ga, 0x60);
    wiiu_mutex_lock(g_pad_lock);
    float ax = g_pad.accel_x, ay = g_pad.accel_y, az = g_pad.accel_z;
    float gx = g_pad.gyro_x,  gy = g_pad.gyro_y,  gz = g_pad.gyro_z;
    float nx = g_pad.angle_x, ny = g_pad.angle_y, nz = g_pad.angle_z;
    wiiu_mutex_unlock(g_pad_lock);

    g_st64(out_ga + 0x00, 16666667ull);
    g_st64(out_ga + 0x08, (uint64_t)(++g_sixaxis_sampling));
    g_stf32(out_ga + 0x10, ax); g_stf32(out_ga + 0x14, ay); g_stf32(out_ga + 0x18, az);
    g_stf32(out_ga + 0x1C, gx); g_stf32(out_ga + 0x20, gy); g_stf32(out_ga + 0x24, gz);
    g_stf32(out_ga + 0x28, nx); g_stf32(out_ga + 0x2C, ny); g_stf32(out_ga + 0x30, nz);
    // Identity 3x3 orientation basis
    g_stf32(out_ga + 0x34, 1.0f);
    g_stf32(out_ga + 0x44, 1.0f);
    g_stf32(out_ga + 0x54, 1.0f);
    g_st32(out_ga + 0x58, 1u); // IsConnected
    c->x[0] = 1;
}

static void hle_hid_init_vibration(Cpu *c) { (void)c; }

static void hle_hid_vibration_handles(Cpu *c) {
    uint64_t out_ga = c->x[0];
    int32_t max_n = (int32_t)c->x[1];
    uint32_t id = c->x[2] ? g_ld32(c->x[2]) : 0;
    int32_t n = max_n < 2 ? max_n : 2;
    if (n < 0) n = 0;
    for (int32_t i = 0; out_ga && i < n; i++) {
        g_st32(out_ga + (uint64_t)i * 4u, 3u | ((id & 0xFFu) << 8) | ((uint32_t)i << 16));
    }
    c->x[0] = (uint64_t)(uint32_t)n;
}

static void hle_hid_vibration_info(Cpu *c) {
    uint64_t info_ga = c->x[0];
    uint32_t h = c->x[1] ? g_ld32(c->x[1]) : 0;
    int side = wiiu_rumble_side(h);
    if (info_ga) {
        g_st32(info_ga + 0, 1u); // LinearResonantActuator
        g_st32(info_ga + 4, side < 0 ? 0u : (uint32_t)(side + 1));
    }
}

static void hle_hid_send_vibration_value(Cpu *c) {
    uint32_t h = c->x[0] ? g_ld32(c->x[0]) : 0;
    uint64_t val_ga = c->x[1];
    if (!val_ga) return;
    WiiuRumbleValue v;
    v.low_amp  = g_ldf32(val_ga + 0);
    v.low_hz   = g_ldf32(val_ga + 4);
    v.high_amp = g_ldf32(val_ga + 8);
    v.high_hz  = g_ldf32(val_ga + 12);
    wiiu_rumble_send(h, &v);
}

static void hle_hid_show_controller_support(Cpu *c) {
    // nn::hid::ShowControllerSupport(ControllerSupportResultInfo *out, const ControllerSupportArg &arg)
    uint64_t out_ga = c->x[0];
    if (out_ga >= GUEST_LO && out_ga + 8 <= GUEST_HI) {
        g_st8(out_ga + 0, 1u);             // player_count = 1
        g_st32(out_ga + 4, NPAD_ID_HANDHELD); // selected_id = Handheld (0x20)
    }
    c->x[0] = 0u; // ResultSuccess
}

void hle_input_register(void) {
    ensure_pad_init();
    hle_register("_ZN2nn3hid21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE", hle_hid_show_controller_support);
    hle_register("_ZN2nn3hid14InitializeNpadEv",        hle_hid_init_npad);
    hle_register("_ZN2nn3hid21InitializeTouchScreenEv", hle_hid_init_touch);
    hle_register("_ZN2nn3hid15GetNpadStyleSetERKj",     hle_hid_style_set);
    hle_register("_ZN2nn3hid20GetNpadJoyAssignmentERKj", hle_hid_joy_assignment);
    hle_register("_ZN2nn3hid22GetNpadControllerColorEPNS0_19NpadControllerColorES2_RKj", hle_hid_controller_color);
    hle_register("_ZN2nn3hid27BindNpadStyleSetUpdateEventERKjPNS_2os15SystemEventTypeENS3_14EventClearModeE", hle_hid_bind_style_event);

    hle_register("_ZN2nn3hid12GetNpadStateEPNS0_16NpadFullKeyStateERKj",  hle_hid_get_npad_state);
    hle_register("_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyDualStateERKj",  hle_hid_get_npad_state);
    hle_register("_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyLeftStateERKj",  hle_hid_get_npad_state);
    hle_register("_ZN2nn3hid12GetNpadStateEPNS0_17NpadHandheldStateERKj", hle_hid_get_npad_state);
    hle_register("_ZN2nn3hid12GetNpadStateEPNS0_17NpadJoyRightStateERKj", hle_hid_get_npad_state);

    hle_register("_ZN2nn3hid13GetNpadStatesEPNS0_16NpadFullKeyStateEiRKj",  hle_hid_get_npad_states);
    hle_register("_ZN2nn3hid13GetNpadStatesEPNS0_16NpadJoyDualStateEiRKj",  hle_hid_get_npad_states);
    hle_register("_ZN2nn3hid13GetNpadStatesEPNS0_16NpadJoyLeftStateEiRKj",  hle_hid_get_npad_states);
    hle_register("_ZN2nn3hid13GetNpadStatesEPNS0_17NpadHandheldStateEiRKj", hle_hid_get_npad_states);
    hle_register("_ZN2nn3hid13GetNpadStatesEPNS0_17NpadJoyRightStateEiRKj", hle_hid_get_npad_states);

    hle_register("_ZN2nn3hid19GetTouchScreenStateILm1EEEvPNS0_16TouchScreenStateIXT_EEE",   hle_hid_touch_state1);
    hle_register("_ZN2nn3hid20GetTouchScreenStatesILm16EEEiPNS0_16TouchScreenStateIXT_EEEi", hle_hid_touch_states16);
    hle_register("_ZN2nn3hid16GetKeyboardStateEPNS0_13KeyboardStateE",                     hle_hid_keyboard_state);
    hle_register("_ZN2nn3hid14GetMouseStatesEPNS0_10MouseStateEi",                         hle_hid_mouse_states);
    hle_register("_ZN2nn3hid16GetDebugPadStateEPNS0_13DebugPadStateE",                     hle_hid_debug_pad_state);

    hle_register("_ZN2nn3hid23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", hle_hid_sixaxis_handles);
    hle_register("_ZN2nn3hid18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE",            hle_hid_sixaxis_start_stop);
    hle_register("_ZN2nn3hid17StopSixAxisSensorERKNS0_19SixAxisSensorHandleE",             hle_hid_sixaxis_start_stop);
    hle_register("_ZN2nn3hid22GetSixAxisSensorStatesEPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE", hle_hid_sixaxis_states);

    hle_register("_ZN2nn3hid25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE",   hle_hid_init_vibration);
    hle_register("_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", hle_hid_vibration_handles);
    hle_register("_ZN2nn3hid22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE", hle_hid_vibration_info);
    hle_register("_ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE", hle_hid_send_vibration_value);
}
