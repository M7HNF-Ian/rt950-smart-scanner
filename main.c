/*
 * Smart Scanner (M7HNF, Dec 2026). Scans the memory channels of one zone with the SDK's scan engine,
 * judges a signal by RSSI against a threshold, and keeps a short "recently heard" list. Receive only: never transmits,
 * never writes channels. Built on the CEC Dock SDK (GPL-3).
 *
 * Keys: V/M start / stop   MENU hold / resume   # skip (this scan)   * monitor this channel   A/B next zone   encoder: step by hand
 *       LEFT / RIGHT pick a tile, UP / DOWN change it   SIDE A the HEARD list   EXIT leave
 */
#include "cec_sdk.h"
#include "cecscan.h"
#include "lang.h"

#define ZCH     99                     /* channels per zone */
#define MAXCH   600                    /* entries in the scan list (several zones) */
#define AF_WORK 8192
#define NHEARD  32                     /* stations in the HEARD list */

static cec_scan_ch_t s_list[MAXCH];
static uint16_t s_idx[MAXCH];          /* absolute channel index of each list entry, 0xFFFF = demo entry */
static int s_n, s_zone = -1;
static char s_zname[16];
static uint8_t s_lang;                  /* 0 English, 1 Italiano, 2 Deutsch, 3 Espanol (lang.h) */
#define TX(id) (LANG[s_lang][id])
static bool s_run, s_demo;
static int s_sql = 4;                  /* squelch level 1..9: a signal must be s_sql * 3 dB above the channel's noise */
#define SQL_DB (s_sql * 3)
static int16_t s_floor[MAXCH];         /* learnt noise of each list entry, dBm; FLOOR_NONE = not measured yet */
#define FLOOR_NONE (-999)
static int s_bfloor[4] = { FLOOR_NONE, FLOOR_NONE, FLOOR_NONE, FLOOR_NONE };   /* quietest channel per receiver chip x AM/FM */
static uint32_t s_tune_t;              /* when the receiver was last tuned */
static int s_conf;                     /* readings in a row above the squelch since the settle ended */
static int s_spk = -1;
static int s_slot;                     /* the radio slot (A/B/C) the scan drives: the radio's own receiver, squelch and audio */
static cec_vfo_cfg_t s_orig; static bool s_orig_ok;   /* the slot as it was, put back when the app ends */
static bool s_sq;                      /* the radio's squelch is open */
static int s_vfo_err;                 /* speaker state we set, -1 = unknown (rx_tune switches it on) */
static uint32_t s_hold_t0;             /* when the signal now held started (kept across priority checks) */
static uint32_t s_prov_t;              /* a provisional stop: waiting for the radio's squelch */
static uint32_t s_misses;              /* provisional stops the radio's squelch did not confirm */
#define CAND_DB 15                     /* dB above the channel's noise that makes a provisional stop */
#define PROV_MS 200
#define CONFIRM 3                      /* readings (5 ms each) a signal must last: a spike right after a retune is not a hit */
static int s_above;                    /* the signal now, dB above the noise (RSSI: not reliable while scanning, kept for the log) */
static int s_sv;                       /* the radio's own S-meter: 0..9 = S0..S9, 10 = S9+10, 11 = S9+20 ... */
static uint32_t s_tune_ms;             /* how long a retune (vfo_set) takes, ms x 10 (average) */
static int s_floor_now = FLOOR_NONE;   /* the noise of the channel tuned now (shown) */
static int s_dbm = -160;
static uint32_t s_tick_t, s_draw_t, s_rate_t, s_steps, s_rate10;
static uint32_t s_open_t;              /* when the current hit started, 0 = no hit */
static int s_peak;

/* the stations heard, the latest first; kept by channel (not by list position), so a change of zones does not mix them up */
typedef struct { uint16_t id, count; uint32_t f10, first, t; int8_t peak; char name[15]; } heard_t;       /* id as idx_of; peak = S-meter of the last time */
static heard_t s_heard[NHEARD];
#define HEARD_GAP 3000u                /* quiet for longer than this: heard again, not the same over */
static int s_nheard;
static cec_scan_t s_scan;
/* The radio's squelch alone decides how long a stop lasts. (0.27 - 0.29 also went by the signal level: with -104 dBm of airband noise
   after a -80 dBm station that never let go.) After a look at a monitored channel the signal gets BACK_WAIT to show again. */
static int s_held = -1;                /* list position of the confirmed stop, -1 = none */
#define BACK_WAIT 800                  /* back from a look: time for the signal to show again */
/* the entry tuned now (a priority visit tunes another entry than pos) */
static int cur_pos(void)
{
    int p = s_scan.in_prio ? s_scan.prio_pos : s_scan.pos; if (p < 0) p = 0;
    uint32_t f = cec_scan_freq(&s_scan);                       /* the entry really tuned (around a priority visit pos and the tuned frequency can differ) */
    if (f && p < s_n && s_list[p].f10 != f) for (int i = 0; i < s_n; i++) if (s_list[i].f10 == f) return i;
    return p;
}

static bool s_all_am;                  /* only airband channels in the scan: the TONE tile becomes AIR WAIT */
static bool is_am(uint32_t f10) { return f10 >= 10800000u && f10 < 13700000u; }

static void name_of(int pos, char *out, int n)
{
    if (pos < 0 || pos >= s_n) { out[0] = 0; return; }
    if (s_idx[pos] == 0xFFFF) { static const char *const DN[] = { "Calling", "", "PMR 1", "", "Tower", "" };
                                dk_sprintf(out, n, "%s", pos < 6 && DN[pos][0] ? DN[pos] : ""); if (!out[0]) dk_sprintf(out, n, "Demo %d", pos + 1); return; }
    cec_ch_t c;
    if (radio->ch_read(s_idx[pos], &c) == 0 && c.name[0]) dk_sprintf(out, n, "%s", c.name);
    else dk_sprintf(out, n, "CH %d", s_idx[pos] + 1);
}

/* the channel's own name, or "" when it has none */
static void real_name(int pos, char *out, int n)
{
    out[0] = 0;
    if (pos < 0 || pos >= s_n) return;
    if (s_idx[pos] == 0xFFFF) { static const char *const DN[] = { "Calling", "", "PMR 1", "", "Tower", "" }; if (pos < 6) dk_sprintf(out, n, "%s", DN[pos]); return; }
    cec_ch_t c;
    if (radio->ch_read(s_idx[pos], &c) == 0 && c.name[0]) { dk_sprintf(out, n, "%s", c.name); int k = (int)strlen(out); while (k && out[k - 1] == ' ') out[--k] = 0; }
}

static void fmt_f(uint32_t f10, char *out, int n)
{
    dk_sprintf(out, n, "%lu.%05lu", (unsigned long)(f10 / 100000u), (unsigned long)(f10 % 100000u));
}

#define R15_SCAN 0x04                   /* the memory channel's Scan tick (CEC Manager, "Scan" column) */
/* append zone z's channels: those with the Scan tick (off 0) or without it (off 1); returns the new count */
static int load_zone(int z, int n, int off)
{
    for (int c = 0; c < ZCH; c++) {
        cec_ch_t ch;
        int idx = z * ZCH + c;
        if (radio->ch_read(idx, &ch) != 0 || !ch.rx_f10 || !radio->rx_allowed(ch.rx_f10)) continue;
        if (off >= 0 && ((ch.r15 & R15_SCAN) ? 0 : 1) != off) continue;
        if (n >= MAXCH) break;
        s_list[n].f10 = ch.rx_f10; s_list[n].flags = 0; s_idx[n] = (uint16_t)idx; n++;
    }
    return n;
}

static uint8_t s_resume = CEC_SCAN_RESUME_CARRIER;
static int s_nprio;                     /* priority entries (0 or 1) */
/* up to two monitored channels */
#define NMON 2
typedef struct {
    uint16_t idx;                      /* channel (absolute index; demo: 0x8000 + list position), 0xFFFF = none */
    int16_t pos;                       /* its list position, -1 = not in the list / monitoring off */
    int16_t row;                       /* its list position also when it is off (its row stays on the screen), -1 = not in the list */
    uint8_t mode;                      /* 0 off, 1 WATCH (its row shows the meter, the scan goes on), 2 PRIORITY (a signal there takes over) */
    bool dual, sq;                     /* heard by the second receiver; signal at the last check */
    int16_t db, sv, nfloor; uint8_t up, dn, ni, lo;        /* level, S-meter, learnt noise, readings in a row above / below */
    uint32_t t, chk, fl_t, up_t;       /* last active, last checked, noise last changed, rise started */
} mon_t;
static mon_t s_mon[NMON] = { { .idx = 0xFFFF, .pos = -1, .row = -1, .db = -160 }, { .idx = 0xFFFF, .pos = -1, .row = -1, .db = -160 } };
static int s_nown;                     /* ... up to here: the zones' channels without the Scan tick (not scanned; by hand, or monitored) */
static int s_nbase;                    /* list entries of the scanned zones; behind them: monitored channels of other zones */
static int mon_at(int pos) { for (int k = 0; k < NMON; k++) if (s_mon[k].pos >= 0 && s_mon[k].pos == pos) return k; return -1; }
static void prio_apply(void);
static uint32_t s_monlog_t;


static void tune_now(void);
static uint8_t s_late[MAXCH];          /* learnt opening time of each list entry, 10 ms units; 0 = not heard yet */
#define LOOK_MON 10000u
static uint32_t s_look_t;              /* last look at the monitored channel while listening to a station (or the start of the hold) */

static uint16_t s_zmask;                /* zones in the scan (bit z) */
static int s_zcur;                      /* the zone the ZONE tile points at */
static uint16_t s_zused[10];            /* channels per zone */
static int s_nskip;                     /* entries skipped for this scan */
static uint32_t s_pass, s_pass_t, s_pass_ms;
static void apply_cfg(void);

/* build the scan list from the zones in s_zmask; a demo list when the radio has no channels (the emulator starts with none) */
static void load_list(void)
{
    for (int i = 0; i < MAXCH; i++) s_floor[i] = FLOOR_NONE;
    for (int i = 0; i < 4; i++) s_bfloor[i] = FLOOR_NONE;
    memset(s_late, 0, sizeof s_late);
    s_floor_now = FLOOR_NONE; s_held = -1; s_nskip = 0; s_pass = 0; s_pass_ms = 0;
    s_n = 0; int nz = 0, last = -1; uint16_t part = 0;
    for (int z = 0; z < 10; z++) if (s_zmask & (1u << z)) {
        int n0 = s_n; s_n = load_zone(z, s_n, 0);
        if (s_n > n0) part |= (uint16_t)(1u << z); else s_n = load_zone(z, s_n, -1);       /* no tick in the whole zone: all of it */
        if (s_n > n0) { nz++; last = z; }
    }
    s_demo = false;
    if (nz == 1) { s_zone = last; radio->zone_label(last, s_zname); if (!s_zname[0]) dk_sprintf(s_zname, sizeof s_zname, TX(S_ZONE), last + 1); }
    else if (nz > 1) dk_sprintf(s_zname, sizeof s_zname, "%d zones", nz);
    if (!s_n) {
        static const uint32_t DEMO[] = { 14550000u, 14572500u, 44600625u, 44603125u, 11830000u, 11857500u };
        s_n = (int)(sizeof DEMO / sizeof DEMO[0]);
        for (int i = 0; i < s_n; i++) { s_list[i].f10 = DEMO[i]; s_list[i].flags = 0; s_idx[i] = 0xFFFF; }
        s_demo = true; s_zone = 0; dk_sprintf(s_zname, sizeof s_zname, "%s", TX(S_DEMOLIST));
    }
    s_all_am = s_n > 0; for (int i = 0; i < s_n; i++) if (!is_am(s_list[i].f10)) { s_all_am = false; break; }
    /* the monitored channel belongs to a zone that is not scanned: add it at the end, so that it is still checked */
    s_nbase = s_n;
    for (int z = 0; z < 10; z++) if (part & (1u << z)) s_n = load_zone(z, s_n, 1);
    s_nown = s_n;
    for (int k = 0; k < NMON; k++) {
        uint16_t id = s_mon[k].idx;
        if (s_demo || id >= 0x8000 || s_n >= MAXCH) continue;
        int i; for (i = 0; i < s_n; i++) if (s_idx[i] == id) break;
        cec_ch_t ch;
        if (i == s_n && radio->ch_read(id, &ch) == 0 && ch.rx_f10 && radio->rx_allowed(ch.rx_f10)) {
            s_list[s_n].f10 = ch.rx_f10; s_list[s_n].flags = 0; s_idx[s_n] = id; s_n++;
            dk_log("monitor channel added from zone %d", id / ZCH + 1);
        }
    }
    prio_apply();
    cec_scan_cfg_t cfg = CEC_SCAN_CFG_DEFAULT;
    cec_scan_init_list(&s_scan, s_list, s_n, &cfg); apply_cfg();
    s_open_t = 0;
    dk_log("scan zone %d '%s' %d ch, %d without the tick%s", s_zone + 1, s_zname, s_nbase, s_nown - s_nbase, s_demo ? " (demo)" : "");
}

/* A/B: scan the next zone that has channels, alone */
static void next_zone(void)
{
    radio->ch_used(s_zused);
    for (int k = 1; k <= 10; k++) {
        int z = (s_zone + k + 10) % 10;
        if (s_zused[z]) { s_zmask = (uint16_t)(1u << z); s_zone = s_zcur = z; break; }
    }
    if (!s_zmask) s_zmask = 1;
    load_list();
}

/* number keys: zone k in or out of the scan (one zone always stays in) */
static void zone_toggle(int z)
{
    radio->ch_used(s_zused);
    if (z < 0 || z > 9 || !s_zused[z]) return;
    uint16_t m = (uint16_t)(s_zmask ^ (1u << z));
    if (!m) return;
    s_zmask = m; load_list();
}
static uint16_t used_mask(void) { uint16_t m = 0; for (int z = 0; z < 10; z++) if (s_zused[z]) m |= (uint16_t)(1u << z); return m; }
/* ZONES tile: up / down steps through each zone alone, then ALL */
static void zone_cycle(int d)
{
    radio->ch_used(s_zused);
    uint8_t opt[11]; int no = 0, cur = -1;
    uint16_t all = used_mask();
    for (int z = 0; z < 10; z++) if (s_zused[z]) opt[no++] = (uint8_t)z;
    if (!no) return;
    if (no > 1) opt[no++] = 10;                                 /* 10 = ALL */
    for (int i = 0; i < no; i++) if ((opt[i] == 10 && s_zmask == all) || (opt[i] < 10 && s_zmask == (1u << opt[i]))) cur = i;
    int k = cur < 0 ? (d > 0 ? 0 : no - 1) : (cur + d + no) % no;
    if (opt[k] == 10) s_zmask = all; else { s_zmask = (uint16_t)(1u << opt[k]); s_zone = opt[k]; }
    load_list();
}
static void zone_text(char *v, int n)
{
    if (s_demo) { dk_sprintf(v, n, "DEMO"); return; }
    int nz = 0; for (int z = 0; z < 10; z++) nz += (s_zmask >> z) & 1;
    if (s_zmask == used_mask() && nz > 1) { dk_sprintf(v, n, "%s", TX(S_ALL)); return; }
    if (nz > 3) { dk_sprintf(v, n, "%d Z", nz); return; }
    int k = 0; v[0] = 0;
    for (int z = 0; z < 10; z++) if ((s_zmask >> z) & 1) k += dk_sprintf(v + k, n - k, "%s%d", k ? "+" : (nz == 1 ? "Z" : ""), z + 1);
}

/* priority / monitored channel: one channel, set with *; the mode (PRIORITY tile) says how often it is checked */
static uint16_t idx_of(int p) { return s_idx[p] == 0xFFFF ? (uint16_t)(0x8000 + p) : s_idx[p]; }
static bool s_dual_ok;                 /* possible with this list */
static int s_dual;                     /* 0 off, 1 copying (tuned there), 2 copying (back here), 3 ready */
static void dual_check(void);
static void prio_apply(void)
{
    s_nprio = 0;
    for (int k = 0; k < NMON; k++) {
        s_mon[k].pos = s_mon[k].row = -1;
        if (s_mon[k].idx != 0xFFFF) for (int i = 0; i < s_n; i++) if (idx_of(i) == s_mon[k].idx) { s_mon[k].row = (int16_t)i; break; }
        if (s_mon[k].mode && s_mon[k].row >= 0) { s_mon[k].pos = s_mon[k].row; s_nprio++; } else s_mon[k].sq = false;
    }
    for (int i = 0; i < s_n; i++) {
        bool on = mon_at(i) >= 0;
        if (on) s_list[i].flags |= CEC_SCAN_PRIORITY; else s_list[i].flags &= (uint8_t)~CEC_SCAN_PRIORITY;
        if (i >= s_nbase) { if (on) s_list[i].flags &= (uint8_t)~CEC_SCAN_SKIP; else s_list[i].flags |= CEC_SCAN_SKIP; }     /* only there to be monitored */
    }
    dual_check();
}
static void mon_put(int k, uint16_t id) { memset(&s_mon[k], 0, sizeof s_mon[k]); s_mon[k].idx = id; s_mon[k].pos = s_mon[k].row = -1; s_mon[k].db = -160; s_mon[k].mode = id != 0xFFFF; }
/* * : the channel here in or out; a third one replaces the older */
static void prio_set_here(void)
{
    uint16_t id = idx_of(cur_pos());
    bool off = false;
    if (s_mon[0].idx == id) { s_mon[0] = s_mon[1]; mon_put(1, 0xFFFF); off = true; }
    else if (s_mon[1].idx == id) { mon_put(1, 0xFFFF); off = true; }
    else if (s_mon[0].idx == 0xFFFF) mon_put(0, id);
    else { if (s_mon[1].idx != 0xFFFF) s_mon[0] = s_mon[1]; mon_put(1, id); }
    prio_apply(); apply_cfg();
    dk_log("priority %s", off ? "cleared" : "set");
}
static void mon_clear(void) { mon_put(0, 0xFFFF); mon_put(1, 0xFFFF); prio_apply(); apply_cfg(); dk_log("monitors cleared"); }
static void prio_name(char *out, int n)
{
    out[0] = 0;
    if (s_mon[1].idx != 0xFFFF) { dk_sprintf(out, n, "%c | %c", "-WP"[s_mon[0].mode], "-WP"[s_mon[1].mode]); return; }      /* top row | second row */
    for (int i = 0; i < s_n; i++) if (idx_of(i) == s_mon[0].idx) { name_of(i, out, n); return; }
    if (s_mon[0].idx != 0xFFFF) dk_sprintf(out, n, "CH %u", (unsigned)(s_mon[0].idx % ZCH + 1));
}

/* skip the entry now on (this scan only): its list flag, no limit */
static void skip_here(uint32_t now)
{
    int pos = s_scan.pos < 0 ? 0 : s_scan.pos;
    if (!s_scan.in_prio && !(s_list[pos].flags & CEC_SCAN_SKIP))      /* on the monitored channel # only moves on */
        { s_list[pos].flags |= CEC_SCAN_SKIP; s_nskip++; }
    s_open_t = 0; s_prov_t = 0; s_held = -1;
    if (s_run) { s_scan.cfg.resume = s_resume; cec_scan_resume(&s_scan, now); }
    dk_log("skip");
}
static void skip_clear(void) { for (int i = 0; i < s_n; i++) s_list[i].flags &= (uint8_t)~CEC_SCAN_SKIP; s_nskip = 0; prio_apply(); }

static void heard_add(int pos, int peak)
{
    if (pos < 0 || pos >= s_n) return;
    uint16_t id = idx_of(pos); uint32_t now = dk->millis();
    int i; heard_t h;
    for (i = 0; i < s_nheard; i++) if (s_heard[i].id == id) break;
    if (peak < 0) peak = 0;
    if (i < s_nheard && now - s_heard[i].t <= HEARD_GAP) {       /* still the same signal: stays where it is in the list */
        s_heard[i].t = now; if (peak > s_heard[i].peak) s_heard[i].peak = (int8_t)peak;
        return;
    }
    if (i < s_nheard) h = s_heard[i];
    else {
        memset(&h, 0, sizeof h); h.id = id; h.f10 = s_list[pos].f10; h.first = now; name_of(pos, h.name, sizeof h.name);
        if (s_nheard < NHEARD) s_nheard++;                       /* full: the oldest goes */
        i = s_nheard - 1;
    }
    for (; i > 0; i--) s_heard[i] = s_heard[i - 1];
    h.t = now; h.peak = (int8_t)peak; if (h.count < 999) h.count++;
    s_heard[0] = h;
    dk_log("heard %s x%u", h.name, h.count);
}

/* a monitored channel still busy */
static void heard_touch(int pos, int peak)
{
    if (pos < 0 || pos >= s_n) return;
    uint16_t id = idx_of(pos);
    for (int i = 0; i < s_nheard; i++) if (s_heard[i].id == id) { s_heard[i].t = dk->millis(); if (peak > s_heard[i].peak) s_heard[i].peak = (int8_t)peak; return; }
}
/* the latest first; two that are busy at the same time do not change places */
static void heard_sort(void)
{
    for (int i = 1; i < s_nheard; i++) if ((int32_t)(s_heard[i].t - s_heard[i - 1].t) > 1000) {
        heard_t h = s_heard[i]; int k = i;
        while (k > 0 && (int32_t)(h.t - s_heard[k - 1].t) > 1000) { s_heard[k] = s_heard[k - 1]; k--; }
        s_heard[k] = h;
    }
}

/* ---- look: the Basic Skin main screen, reworked for scanning ---- */
#include "build/assets.h"
#define C_BG    RGB565(10, 12, 15)
#define C_CARD  RGB565(30, 34, 40)
#define C_EDGE  RGB565(52, 57, 64)
#define C_TXT   RGB565(232, 234, 238)
#define C_MUTE  RGB565(128, 133, 145)
#define C_DIMS  RGB565(60, 65, 74)
#undef C_CYAN
#define C_CYAN  RGB565(80, 182, 232)
#define C_PURP  RGB565(150, 112, 232)
#define C_TEAL  RGB565(0, 120, 122)
#define C_RX    RGB565(98, 214, 120)
#define C_AMB   RGB565(255, 186, 48)
#undef C_RED
#define C_RED   RGB565(226, 76, 70)
#define C_ORNG  RGB565(232, 96, 40)

static cec_font_t F_S11, F_S14, F_S20, F_M11, F_M16, F_M26, F_BIG, F_NAME, F_L11, F_L14;
static bool s_fonts, s_big, s_nfont;

enum { T_SQL, T_RESUME, T_HANG, T_ZONE, T_PRIO, T_TONE, T_ALERT, T_SKIP, T_N };
static bool s_tone;                    /* use the channels' receive tones (CTCSS / DCS) */
static int s_alert = 1;                /* on a new signal: 0 nothing, 1 wake the screen, 2 beep, 3 both */
static bool s_page;                    /* the HEARD list is shown */
static int s_zline = -1;               /* the zone whose name the channel line shows (no room at the top), -1 none */
static bool s_dark;                    /* Side B: screen off - no drawing, signals do not wake the screen; any key turns it back on */
/* The top row (clock, battery) is the app's own: "size": "full" in package.json, so that the Dock does not draw it again while the screen is
   off (it did, once a minute). Drawn again when something on it changes, and at least once a minute. */
static uint32_t s_bar_key, s_bar_t, s_bar_dt;
static uint32_t bar_key(void)
{
    cec_radio_info_t ri; memset(&ri, 0, sizeof ri); radio->radio_info(&ri);
    return (ri.gps_time ? ri.gps_hh * 60u + ri.gps_mm + 1u : 0u) | (uint32_t)(ri.batt_level & 15) << 11 | (uint32_t)(ri.gps_fix & 3) << 15 |
           (uint32_t)(ri.bluetooth & 3) << 17;
}
static void bar_draw(void) { s_bar_key = bar_key(); s_bar_dt = dk->millis(); if (gfx->h.ver >= 2) gfx->std_status_bar(false); else gfx->status_bar(); }
static void bar_tick(uint32_t now)
{
    if (s_dark || now - s_bar_t < 1000) return;
    s_bar_t = now; if (bar_key() != s_bar_key || now - s_bar_dt >= 60000) { bar_draw(); dk_log("top row drawn"); }
}
static void sig_wake(void) { if ((s_alert & 1) && !s_dark) dk->backlight_wake(); }
static int s_tile;                       /* the picked tile (LEFT / RIGHT), UP / DOWN change it */
static uint16_t s_hang = 2000, s_settle = 120;
static bool s_latch;                   /* the squelch opened (CONFIRM readings) at some time during this visit */
#define AIR_PROV_MS 600                /* airband: after a stop, time for a fluttering squelch to open again */
/* Airband (AM) time per channel. On the radio the squelch opened ~360 ms after a retune while scanning on strong stations, and a weak
   one (ATIS, -95 dBm) needed the 800 ms setting. 0 = AUTO: AIR_BASE for every channel, AIR_DEEP for a quarter of them each pass (so
   each gets it every 4th pass), and a channel that opened late before always gets that time + AIR_MARGIN. */
static uint16_t s_air_wait = 0;
#define AIR_BASE 450
#define AIR_DEEP 800
#define AIR_MARGIN 150
#define CROSS_WAIT 500
/* FM (0.35): a weak station opens the radio's squelch later than a strong one, often after the 120 ms look, and was scanned past
   (PMR, Ian 26 Dec). As on airband: each channel gets FM_DEEP every 4th pass, and a channel that opened late gets its time + FM_MARGIN. */
#define FM_DEEP 400
#define FM_MARGIN 80
static bool s_cross;                   /* the last retune changed AM / FM or the receiver chip */
static uint32_t s_prev_f;
static uint16_t s_sq_ms;               /* tune -> squelch open on this channel, 0 = not (yet) opened */
static uint16_t settle_of(uint32_t f10)
{
    if (!is_am(f10)) {
        if (!s_cross) {
            int q = cur_pos(); if (q >= s_n) return s_settle;
            if (s_late[q]) { int w = s_late[q] * 10 + FM_MARGIN; return (uint16_t)(w < s_settle ? s_settle : w); }
            return (((uint32_t)q + s_pass) & 3) ? s_settle : FM_DEEP;
        }
        int q = cur_pos();                                      /* from airband to FM or to the other receiver chip: the squelch needs longer */
        return (uint16_t)(q < s_n && s_late[q] ? s_late[q] * 10 + AIR_MARGIN : CROSS_WAIT);
    }
    if (s_air_wait) return s_air_wait;
    int p = cur_pos(); if (p >= s_n) return AIR_BASE;
    if (s_late[p]) { int w = s_late[p] * 10 + AIR_MARGIN; return (uint16_t)(w < AIR_BASE ? AIR_BASE : w); }
    return (((uint32_t)p + s_pass) & 3) ? AIR_BASE : AIR_DEEP;
}

static bool streq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static int font_h(int id) { static const uint8_t H[8] = { 11, 14, 20, 11, 16, 26, 46, 32 }; return H[id]; }
static const cec_font_t *fnt(int id)
{
    static const cec_font_t *const T[8] = { &F_S11, &F_S14, &F_S20, &F_M11, &F_M16, &F_M26, &F_BIG, &F_NAME }; return T[id];
}
#define F_IDBIG 6
#define F_IDNAME 7
static int oem_of(int id) { return font_h(id) >= 20 ? FONT24 : font_h(id) >= 16 ? FONT16 : FONT12; }
/* Other languages: the accented letters come from the small asset fonts L11 / L14 (only those letters), the rest from the standard
   fonts, run by run. ASCII-only text takes the plain path. */
static bool has_utf8(const char *s) { while (*s) if ((uint8_t)*s++ >= 0x80) return true; return false; }
static int mixed(int fid, int y, int x, const char *s, uint16_t fg, uint16_t bg, bool draw)
{
    const cec_font_t *a = fnt(fid), *l = fid == CEC_FONT_S11 ? &F_L11 : &F_L14;
    char run[56]; int w = 0;
    while (*s) {
        bool hi = (uint8_t)*s >= 0x80; int k = 0;
        while (*s && ((uint8_t)*s >= 0x80) == hi && k < (int)sizeof run - 1) run[k++] = *s++;
        while (hi && *s && ((uint8_t)*s & 0xC0) == 0x80 && k < (int)sizeof run - 1) run[k++] = *s++;      /* never split a letter */
        run[k] = 0;
        if (draw) x = font->text(hi ? l : a, y, x, run, fg, bg); else w += font->width(hi ? l : a, run);
    }
    return draw ? x : w;
}
#define MIXED(fid, s) (s_lang && s_fonts && ((fid) == CEC_FONT_S11 || (fid) == CEC_FONT_S14) && has_utf8(s))
static int tw(int fid, const char *s) { if (MIXED(fid, s)) return mixed(fid, 0, 0, s, 0, 0, false);
    if (fid == F_IDNAME) return s_nfont ? font->width(&F_NAME, s) : gfx->text_width(s, FONT24);
    return (fid == F_IDBIG ? s_big : s_fonts) ? font->width(fnt(fid), s) : gfx->text_width(s, fid == F_IDBIG ? FONT24 : oem_of(fid)); }
static int txt(int fid, int y, int x, const char *s, uint16_t fg, uint16_t bg)
{
    if (MIXED(fid, s)) return mixed(fid, y, x, s, fg, bg, true);
    if (fid == F_IDNAME) return s_nfont ? font->text(&F_NAME, y, x, s, fg, bg) : gfx->text(y + 6, x, s, FONT24, bg, fg);
    if (fid == F_IDBIG && !s_big) return gfx->text(y + 14, x, s, FONT24, bg, fg);
    if (s_fonts) return font->text(fnt(fid), y, x, s, fg, bg);
    return gfx->text(y, x, s, oem_of(fid), bg, fg);
}

/* a cached text box: redrawn only when its text / colours change */
enum { FD_PILLS, FD_FREQ, FD_FREQ2, FD_PROG, FD_MODE, FD_NAME, FD_L2, FD_L3, FD_BOX, FD_SREAD, FD_LAST, FD_LMETER, FD_TABS,
       FD_T0, FD_N = FD_T0 + T_N };
static char s_fd[FD_N][52];
static int s_meter_key = -1;
static bool fd_same(int id, const char *s) { if (streq(s_fd[id], s)) return true; dk_sprintf(s_fd[id], sizeof s_fd[id], "%s", s); return false; }

static void rbox(int y, int x, int w, int h, uint16_t fill, uint16_t edge, uint16_t outer)
{
    gfx->fill(y, x, w, h, edge);
    gfx->fill(y + 1, x + 1, w - 2, h - 2, fill);
    gfx->fill(y, x, 2, 1, outer); gfx->fill(y, x + w - 2, 2, 1, outer); gfx->fill(y + h - 1, x, 2, 1, outer); gfx->fill(y + h - 1, x + w - 2, 2, 1, outer);
    gfx->fill(y + 1, x, 1, 1, outer); gfx->fill(y + 1, x + w - 1, 1, 1, outer); gfx->fill(y + h - 2, x, 1, 1, outer); gfx->fill(y + h - 2, x + w - 1, 1, 1, outer);
}
static int pill(int y, int x, int fid, const char *s, uint16_t fg, uint16_t fill, uint16_t bg)
{
    int w = tw(fid, s) + 12, h = font_h(fid) + 6;
    if (fill != bg) rbox(y, x, w, h, fill, fill, bg);
    txt(fid, y + 3, x + 6, s, fg, fill);
    return x + w;
}

static void s_reading(int sv, char *out, int n)
{
    if (sv <= 9) dk_sprintf(out, n, "S%d", sv < 0 ? 0 : sv); else dk_sprintf(out, n, "S9+%d", (sv - 9) * 10);
}

/* tick meter as on the Basic Skin: 24 ticks over 0 .. 48 dB above the noise (2 dB each), an orange base line, the squelch as a red mark */
#define NTICK 24
static int tick_of(int sv) { int v = sv * 2; return v < 0 ? 0 : v > NTICK ? NTICK : v; }
static void tick_meter(int y, int dbm, bool rx, bool show_thr)
{
    int on = tick_of(dbm), th = tick_of(SQL_DB);
    gfx->fill(y, 8, 10, 14, C_BG); txt(CEC_FONT_S14, y - 1, 8, "S", C_TXT, C_BG);
    gfx->fill(y - 2, 22, NTICK * 5 + 2, 20, C_BG);
    for (int i = 0; i < NTICK; i++) {
        int h = (i % 2) ? 7 : 12;
        uint16_t c = i < on ? (rx ? (i >= NTICK - 2 ? C_RED : i >= tick_of(9) ? C_AMB : C_RX) : C_CYAN) : C_DIMS;
        gfx->fill(y + 12 - h, 24 + i * 5, 2, h, c);
    }
    gfx->fill(y + 14, 24, NTICK * 5 - 3, 2, C_ORNG);
    if (show_thr) gfx->fill(y + 16, 23 + th * 5, 4, 3, C_RED);
}

static void fmt_big(uint32_t f10, char *big, int nb, char *small, int ns)
{
    dk_sprintf(big, nb, "%lu.%03lu", (unsigned long)(f10 / 100000u), (unsigned long)((f10 / 100u) % 1000u));
    dk_sprintf(small, ns, "%02lu", (unsigned long)(f10 % 100u));
}

static void tile_val(int t, char *v, int n, char *l, int nl, uint16_t *bar, int *dots)
{
    *dots = -1;
    switch (t) {
    case T_SQL: dk_sprintf(v, n, "%d", s_sql); dk_sprintf(l, nl, "%s", TX(S_SQUELCH)); *bar = C_CYAN; *dots = s_sql; break;
    case T_RESUME: dk_sprintf(v, n, "%s", TX(s_resume == CEC_SCAN_RESUME_CARRIER ? S_CARR : s_resume == CEC_SCAN_RESUME_TIME ? S_TIME : S_HOLDV));
                   dk_sprintf(l, nl, "%s", TX(S_RESUME)); *bar = C_AMB; break;
    case T_HANG: dk_sprintf(v, n, "%u.%us", s_hang / 1000, (s_hang % 1000) / 100); dk_sprintf(l, nl, "%s", TX(S_DELAY)); *bar = C_AMB; break;
    case T_ZONE: zone_text(v, n); dk_sprintf(l, nl, "%s", TX(S_ZONES)); *bar = C_PURP; break;
    case T_PRIO: { const char *const M[3] = { TX(S_MONOFF), TX(S_WATCH), TX(S_PRIORITY) };
                   if (s_mon[0].idx == 0xFFFF) dk_sprintf(v, n, "%s", TX(S_SET)); else { prio_name(v, n); if (n > 7) v[6] = 0; }
                   dk_sprintf(l, nl, "%s", s_mon[1].idx != 0xFFFF ? TX(S_MONITORS) : M[s_mon[0].mode]); *bar = s_mon[0].mode == 2 || s_mon[1].mode == 2 ? C_RED : C_AMB; } break;
    case T_TONE: if (s_all_am) { if (s_air_wait) dk_sprintf(v, n, "%u", s_air_wait); else dk_sprintf(v, n, "%s", TX(S_AUTO)); dk_sprintf(l, nl, "%s", TX(S_AIRWAIT)); *bar = C_TEAL; break; }
                 dk_sprintf(v, n, "%s", TX(s_tone ? S_ON : S_OFF)); dk_sprintf(l, nl, "%s", TX(S_TONESQL)); *bar = C_TEAL; break;
    case T_ALERT: dk_sprintf(v, n, "%s", TX(S_A_OFF + (s_alert & 3)));
                  dk_sprintf(l, nl, "%s", TX(S_ALERT)); *bar = C_RX; break;
    default: dk_sprintf(v, n, "%d", s_nskip); dk_sprintf(l, nl, "%s", TX(S_SKIPPED)); *bar = C_RED; break;
    }
}

static void draw_tile(int t, bool force)
{
    char v[12], l[12], key[44]; uint16_t bar; int dots;
    tile_val(t, v, sizeof v, l, sizeof l, &bar, &dots);
    dk_sprintf(key, sizeof key, "%s|%s|%d", v, l, t == s_tile);
    if (!force && fd_same(FD_T0 + t, key)) return;
    if (force) fd_same(FD_T0 + t, key);
    int col = t % 4, row = t / 4, x = 6 + col * 58, y = 244 + row * 38, w = 54, h = 35;
    bool sel = t == s_tile;
    rbox(y, x, w, h, C_CARD, sel ? C_CYAN : C_EDGE, C_BG);
    if (dots >= 0) { for (int i = 0; i < 8; i++) gfx->fill(y + 4, x + 8 + i * 5, 3, 2, i < dots ? bar : C_DIMS); }
    else gfx->fill(y + 4, x + 7, w - 14, 2, bar);
    txt(CEC_FONT_S14, y + 8, x + (w - tw(CEC_FONT_S14, v)) / 2, v, C_TXT, C_CARD);
    txt(CEC_FONT_S11, y + 22, x + (w - tw(CEC_FONT_S11, l)) / 2, l, sel ? C_CYAN : C_MUTE, C_CARD);
}

static void age_txt(uint32_t ms_ago, char *out, int n)
{
    uint32_t a = ms_ago / 1000u;
    if (a < 60) dk_sprintf(out, n, TX(S_AGE_S), (unsigned long)a);
    else if (a < 3600) dk_sprintf(out, n, TX(S_AGE_M), (unsigned long)(a / 60));
    else dk_sprintf(out, n, TX(S_AGE_H), (unsigned long)(a / 3600));
}

static void tone_txt(uint16_t t, bool dcs, char *out, int n)
{
    if (!t) out[0] = 0;
    else if (dcs) dk_sprintf(out, n, " DCS %u", t);
    else dk_sprintf(out, n, " T %u.%u", t / 10, t % 10);
}
static bool chan_info(int pos, char *out, int n)        /* true for a repeater channel */
{
    if (pos < 0 || pos >= s_n || s_idx[pos] == 0xFFFF) { dk_sprintf(out, n, "%s", TX(S_DEMOCH)); return false; }
    cec_ch_t c;
    if (radio->ch_read(s_idx[pos], &c) != 0) { out[0] = 0; return false; }
    char tn[16]; tone_txt(c.tx_tone, (c.r15 & 0x80) != 0, tn, sizeof tn);
    int32_t sh = (int32_t)c.tx_f10 - (int32_t)c.rx_f10;
    if (sh == 0 || !c.tx_f10) { dk_sprintf(out, n, "simplex%s", tn); return false; }
    uint32_t a = (uint32_t)(sh < 0 ? -sh : sh) / 1000u;     /* 10 kHz units */
    dk_sprintf(out, n, "%s %c%lu.%02lu MHz%s", TX(S_RPT), sh < 0 ? '-' : '+', (unsigned long)(a / 100), (unsigned long)(a % 100), tn);
    return true;
}

#define ROW_Y(r) (152 + (r) * 46)
/* the two texts of a row: the channel name large, its frequency small beside the meter */
static void row_text(int y, int x, const char *name, uint32_t f10, const char *st, uint16_t cn, uint16_t cf, uint16_t cs)
{
    char nm[16], fq[16]; dk_sprintf(nm, sizeof nm, "%s", name); fmt_f(f10, fq, sizeof fq);
    int sx = 236 - tw(CEC_FONT_S14, st), k = (int)strlen(nm);
    while (k > 1 && x + tw(CEC_FONT_S20, nm) > sx - 6) nm[--k] = 0;
    txt(CEC_FONT_S20, y, x, nm, cn, C_BG);
    txt(CEC_FONT_S14, y + 3, sx, st, cs, C_BG);
    txt(CEC_FONT_S14, y + 21, 236 - tw(CEC_FONT_S14, fq), fq, cf, C_BG);
}
static void draw_mon(int row, int k, uint32_t now, bool full)
{
    const mon_t *m = &s_mon[k]; int y = ROW_Y(row), id = row ? FD_LMETER : FD_LAST;
    int p = m->row; bool act = m->mode && m->sq && now - m->chk < 3000;
    char st[16], nm[16], b[48];
    /* how it is watched now: LIVE all the time, TURNS = the scan looks in now and then, WAIT = not at the moment, OFF = switched off */
    bool still = !s_run || s_scan.state == CEC_SCAN_PAUSED, here = p == cur_pos() && (still || s_scan.state == CEC_SCAN_HOLDING);
    int hw = !m->mode ? S_ROWOFF : m->dual ? (s_dual == 3 ? S_LIVE : S_WAIT) : here ? S_LIVE : still ? S_WAIT : S_TURNS;
    const char *how = TX(hw);
    uint16_t hc = act ? C_RX : hw == S_LIVE ? C_CYAN : hw == S_TURNS ? C_AMB : C_DIMS;        /* green only with a signal */
    if (!m->mode) st[0] = 0;
    else if (s_dual_ok && m->dual && s_dual != 3) dk_sprintf(st, sizeof st, "%s", TX(S_SETUP));
    else if (!m->dual && still && !here) dk_sprintf(st, sizeof st, "%s", TX(is_am(s_list[p].f10) ? S_SCANONLY : S_SAMECHIP));        /* stopped on a channel that needs its receiver */
    else if (!m->chk) dk_sprintf(st, sizeof st, "%s", TX(S_NOTCHK));
    else if (act) dk_sprintf(st, sizeof st, "%s", TX(S_ACTIVE));
    else if (m->t) age_txt(now - m->t, st, sizeof st);
    else dk_sprintf(st, sizeof st, "%d dBm", m->db);
    name_of(p, nm, sizeof nm);
    dk_sprintf(b, sizeof b, "M%d|%d|%d|%s|%s|%s", p, m->mode, act ? m->sv : 0, st, nm, how);
    if (fd_same(id, b) && !full) return;
    gfx->fill(y, 0, 240, 40, C_BG);
    int x = pill(y, 6, CEC_FONT_S11, how, hc == C_DIMS ? C_TXT : C_BG, hc, C_BG) + 4;
    if (x < 50) x = 50;
    if (m->mode) {                                                           /* its mode, as on the tile */
        const char *ml = m->mode == 2 ? "P" : "W"; uint16_t mc = m->mode == 2 ? C_RED : C_AMB;
        rbox(y, x, 15, 17, mc, mc, C_BG);
        txt(CEC_FONT_S11, y + 3, x + (15 - tw(CEC_FONT_S11, ml)) / 2, ml, m->mode == 2 ? C_TXT : C_BG, mc);
    }
    x += 19;
    tick_meter(y + 22, act ? m->sv : 0, act, false);
    row_text(y, x, nm, s_list[p].f10, st, act ? C_RX : m->mode ? C_TXT : C_MUTE, act ? C_RX : m->mode ? C_CYAN : C_MUTE, act ? C_RX : C_MUTE);
}
static void draw_prev(int row, int h, uint32_t now, bool full)
{
    int y = ROW_Y(row), id = row ? FD_LMETER : FD_LAST; bool have = h < s_nheard;
    char fb[12], fs[4], ag[12], nm[16], b[48];
    if (have) { fmt_big(s_heard[h].f10, fb, sizeof fb, fs, sizeof fs); age_txt(now - s_heard[h].t, ag, sizeof ag); dk_sprintf(nm, sizeof nm, "%s", s_heard[h].name);
                dk_sprintf(b, sizeof b, "%s%s|%s|%s", fb, fs, nm, ag); }
    else dk_sprintf(b, sizeof b, "-%d", h);
    if (fd_same(id, b) && !full) return;
    gfx->fill(y, 0, 240, 40, C_BG);
    if (!have) { if (row == 1) txt(CEC_FONT_S14, y + 10, 8, TX(S_EARLIER), C_MUTE, C_BG); return; }
    int x = pill(y, 6, CEC_FONT_S11, TX(S_PREV), C_TXT, C_DIMS, C_BG) + 6;
    if (x < 52) x = 52;
    tick_meter(y + 22, s_heard[h].peak, true, false);
    row_text(y, x, nm, s_heard[h].f10, ag, C_TXT, C_MUTE, C_MUTE);
}
/* ---- the received audio as a coloured spectrum with a small waterfall (as on the Basic Skin), in the place of the scan position while a
   station is heard. The Dock takes the audio and does the FFT. ---- */
#define AX 178
#define AW 58
#define ASY 49
#define ASH 28
#define AWY 79
#define AWH 18
static uint8_t s_awork[AF_WORK] __attribute__((aligned(8)));
static uint8_t s_acol[AW], s_adis[AW], s_apk[AW], s_amem[AW * AWH / 2];
static cec_wf_t s_awf;
static bool s_aok, s_aud, s_alog;      /* available, shown now */
static uint32_t s_aud_t, s_aud_on;     /* last frame, last time a station was heard */
static void aud_init(void)
{
    uint32_t need = scope ? scope->af_bytes(128) : 0;
    s_aok = scope && need <= sizeof s_awork && scope->af_begin(s_awork, need, 128);
    dk_log("audio scope %s, %lu bytes", s_aok ? "ready" : "off", (unsigned long)need);
}
static void aud_tick(uint32_t now)
{
    if (!s_aok) return;
    bool rx = s_sq && (s_open_t || !s_run || s_scan.state == CEC_SCAN_PAUSED);
    if (rx) s_aud_on = now;
    bool show = !s_page && !s_dark && (rx || (s_aud && now - s_aud_on < 600));   /* no flapping in the gaps of a weak signal; nothing (no FFT either) while the screen is off */
    if (show != s_aud) {
        s_aud = show; s_alog = false;
        if (show) {
            memset(s_adis, 0, sizeof s_adis); memset(s_apk, 0, sizeof s_apk); memset(s_amem, 0, sizeof s_amem);
            scope->wf_init(&s_awf, s_amem, AW, AWH, 4);
            gfx->fill(48, AX - 1, AW + 4, 50, C_BG);
        } else s_fd[FD_PROG][0] = 1;                                     /* the scan position again */
    }
    if (!show || now - s_aud_t < 60) return;
    s_aud_t = now;
    int lv = 0;
    if (scope->af_frame(s_acol, AW, 3000u, &lv) != 1) return;
    if (!s_alog) { s_alog = true; dk_log("audio scope on %d dBFS", lv); }
    scope->smooth(s_adis, s_apk, s_acol, AW, 14, 4);
    scope->spectrum(ASY, AX, AW, ASH, s_adis, s_apk, CEC_PAL_SPECTRUM, C_BG, 0, CEC_SP_FILL | CEC_SP_PEAK);
    scope->wf_push(&s_awf, s_acol); scope->wf_draw(&s_awf, AWY, AX, CEC_PAL_CLASSIC);
}
/* ---- the HEARD list (SIDE A): every station the scan stopped on or a monitored channel heard, the latest first ---- */
#define HROWS 8
#define HROW_Y(r) (47 + (r) * 28)
static uint16_t s_hsel = 0xFFFF;       /* the picked station, 0xFFFF = the top one, whichever that is */
static int s_htop;                     /* first row shown */
static int hsel(void) { for (int i = 0; i < s_nheard; i++) if (s_heard[i].id == s_hsel) return i; return 0; }
static void hmove(int d)
{
    int i = hsel() + d; if (i > s_nheard - 1) i = s_nheard - 1; if (i < 0) i = 0;
    s_hsel = i && s_nheard ? s_heard[i].id : 0xFFFF;
}
/* the radio's clock (local time) ms_ago, or "" when it is not set */
static void clock_txt(uint32_t ms_ago, char *out, int n)
{
    cec_radio_info_t ri; memset(&ri, 0, sizeof ri); radio->radio_info(&ri); out[0] = 0;
    if (!ri.gps_time) return;
    int m = (int)((ri.gps_hh * 60u + ri.gps_mm + 1440u - (ms_ago / 60000u) % 1440u) % 1440u);
    dk_sprintf(out, n, "%02d:%02d", m / 60, m % 60);
}
static void draw_page(bool full)
{
    char b[52], ag[12], sr[10], fq[16]; uint32_t now = dk->millis();
    if (full) {
        gfx->clear(C_BG);
        bar_draw();
        for (int i = 0; i < FD_N; i++) s_fd[i][0] = 1;
        txt(CEC_FONT_S11, 306, 8, TX(S_MENUGO), C_MUTE, C_BG);
        txt(CEC_FONT_S11, 306, 120 - tw(CEC_FONT_S11, TX(S_HOLDCLR)) / 2, TX(S_HOLDCLR), C_MUTE, C_BG);
        txt(CEC_FONT_S11, 306, 232 - tw(CEC_FONT_S11, TX(S_EXITBACK)), TX(S_EXITBACK), C_MUTE, C_BG);
    }
    const char *st = TX(!s_run ? S_STOP : s_open_t ? S_SIGNAL : s_scan.state == CEC_SCAN_PAUSED ? S_PAUSE : s_scan.state == CEC_SCAN_HOLDING ? S_HOLD : S_SCAN);
    dk_sprintf(b, sizeof b, "%d|%s", s_nheard, st);
    if (!fd_same(HROWS, b) || full) {
        gfx->fill(22, 0, 240, 23, C_BG);
        int x = pill(23, 6, CEC_FONT_S14, TX(S_HEARD), C_TXT, C_PURP, C_BG) + 8;
        dk_sprintf(b, sizeof b, TX(s_nheard == 1 ? S_STATION1 : S_STATIONS), s_nheard);
        txt(CEC_FONT_S14, 26, x, b, C_MUTE, C_BG);
        pill(23, 236 - tw(CEC_FONT_S14, st) - 12, CEC_FONT_S14, st, s_run ? C_BG : C_TXT, !s_run ? C_DIMS : s_open_t ? C_RX : s_scan.state == CEC_SCAN_SCANNING ? C_CYAN : C_AMB, C_BG);
    }
    int sel = hsel();
    if (sel < s_htop) s_htop = sel;
    if (sel >= s_htop + HROWS) s_htop = sel - HROWS + 1;
    for (int r = 0; r < HROWS; r++) {
        int i = s_htop + r, y = HROW_Y(r);
        const heard_t *h = &s_heard[i];
        if (i >= s_nheard) {
            if (fd_same(r, "-") && !full) continue;
            gfx->fill(y, 0, 240, 28, C_BG);
            if (!s_nheard && r == 3) txt(CEC_FONT_S14, y + 6, 120 - tw(CEC_FONT_S14, TX(S_NOTHING)) / 2, TX(S_NOTHING), C_MUTE, C_BG);
            continue;
        }
        bool on = now - h->t < 1000; uint16_t bg = i == sel ? C_CARD : C_BG;
        if (on) dk_sprintf(ag, sizeof ag, "%s", TX(S_NOW)); else age_txt(now - h->t, ag, sizeof ag);
        s_reading(h->peak, sr, sizeof sr);
        dk_sprintf(b, sizeof b, "%u|%lu|%s|%s|%u|%d", h->id, (unsigned long)h->f10, ag, sr, h->count, i == sel);
        if (fd_same(r, b) && !full) continue;
        if (i == sel) { gfx->fill(y + 27, 0, 240, 1, C_BG); rbox(y, 4, 232, 27, C_CARD, C_CYAN, C_BG); } else { gfx->fill(y, 0, 240, 27, C_BG); gfx->fill(y + 27, 8, 224, 1, C_CARD); }
        txt(CEC_FONT_S14, y + 1, 10, h->name, on ? C_RX : C_TXT, bg);
        fmt_f(h->f10, fq, sizeof fq); txt(CEC_FONT_M11, y + 15, 10, fq, C_CYAN, bg);
        dk_sprintf(b, sizeof b, "x%u", h->count); txt(CEC_FONT_S14, y + 7, 140 - tw(CEC_FONT_S14, b), b, C_MUTE, bg);
        txt(CEC_FONT_S14, y + 7, 150, sr, C_RX, bg);
        txt(CEC_FONT_S14, y + 7, 230 - tw(CEC_FONT_S14, ag), ag, on ? C_RX : C_MUTE, bg);
    }
    b[0] = 0;
    if (s_nheard) {
        char c1[8], c2[8]; clock_txt(now - s_heard[sel].first, c1, sizeof c1); clock_txt(now - s_heard[sel].t, c2, sizeof c2);
        if (c1[0]) dk_sprintf(b, sizeof b, TX(S_FIRSTLAST), c1, c2);
        else { char a1[12]; age_txt(now - s_heard[sel].first, a1, sizeof a1); dk_sprintf(b, sizeof b, TX(S_FIRST), a1); }
    }
    if (!fd_same(HROWS + 1, b) || full) { gfx->fill(280, 0, 240, 18, C_BG); txt(CEC_FONT_S14, 282, 8, b, C_TXT, C_BG); }
}
static void tune_now(void);
/* MENU on the list: stop the scan and sit on that channel. One from a zone that is not in the scan goes behind the list, where the scan does not visit it. */
static bool heard_go(const heard_t *h)
{
    int p; for (p = 0; p < s_n; p++) if (idx_of(p) == h->id) break;
    if (p == s_n) {
        if (s_demo || h->id >= 0x8000 || s_n >= MAXCH) return false;
        s_list[p].f10 = h->f10; s_list[p].flags = CEC_SCAN_SKIP; s_idx[p] = h->id; s_floor[p] = FLOOR_NONE; s_late[p] = 0;
        s_n++; s_scan.n = (uint16_t)s_n;
    }
    s_run = false; s_held = -1; s_open_t = s_prov_t = s_hold_t0 = 0;
    s_scan.in_prio = 0; s_scan.was_hold_prio = 0; s_scan.settling = 0; s_scan.force_go = 0; s_scan.fresh = 0; s_scan.cfg.resume = s_resume;
    s_scan.pos = p; s_scan.cur = s_list[p].f10; cec_scan_pause(&s_scan);
    tune_now(); dual_check();
    dk_log("go to %s pos %d", h->name, p);
    return true;
}
static void draw_all(bool full)
{
    if (s_dark) return;
    heard_sort();
    if (s_page) { draw_page(full); return; }
    char b[80], nm[16], big[12], sm[4], fq[16];
    uint32_t now = dk->millis();
    if (!full && s_run && s_scan.state == CEC_SCAN_SCANNING && (s_scan.in_prio || s_scan.was_hold_prio)) return;   /* a quick look at the monitored channel: keep the picture, no flicker */
    bool hit = s_open_t != 0;
    bool sig = hit || (s_sq && (!s_run || s_scan.state == CEC_SCAN_PAUSED));      /* green = a signal, also when stopped on the channel */
    int pos = cur_pos();                                    /* the channel really tuned: the monitored one during its checks and hits */
    uint32_t f10 = cec_scan_freq(&s_scan) ? cec_scan_freq(&s_scan) : s_list[pos].f10;
    if (full) {
        gfx->clear(C_BG);
        bar_draw();
        gfx->fill(147, 6, 228, 1, C_EDGE);
        for (int i = 0; i < FD_N; i++) s_fd[i][0] = 1;
        s_meter_key = -1;
    }

    /* row 1: state pill + zone pills */
    const char *st = TX(!s_run ? S_STOP : hit ? S_SIGNAL : s_scan.state == CEC_SCAN_PAUSED ? S_PAUSE : s_scan.state == CEC_SCAN_HOLDING ? S_HOLD : S_SCAN);
    uint16_t pc = !s_run ? C_DIMS : hit ? C_RX : s_scan.state == CEC_SCAN_SCANNING ? C_CYAN : C_AMB;
    int cz = -1;                                            /* the zone of the channel tuned now: its name is shown */
    { int cp = cur_pos(); if (!s_demo && cp >= 0 && cp < s_n && s_idx[cp] != 0xFFFF && s_idx[cp] / ZCH < 10) cz = s_idx[cp] / ZCH; }
    dk_sprintf(b, sizeof b, "%s|%u|%d", st, s_zmask, cz);
    if (!fd_same(FD_PILLS, b) || full) {
        gfx->fill(23, 0, 240, 22, C_BG);
        int x = pill(23, 6, CEC_FONT_S14, st, s_run ? C_BG : C_TXT, pc, C_BG) + 6;
        if (s_demo) x = pill(23, x, CEC_FONT_S14, s_zname, C_TXT, C_PURP, C_BG) + 6;
        /* the zones: ALL + the zone being scanned when every zone is in; else the names when they all fit; else numbered chips
           (= the number keys) of the zones in the scan with the one being scanned by name; no room for that: its chip outlined and
           its name on the channel line instead */
        s_zline = -1;
        if (!s_demo) {
            char zl[10][14]; int need = 0, nused = 0;
            for (int z = 0; z < 10; z++) {
                zl[z][0] = 0;
                if (!s_zused[z]) continue;
                nused++;
                radio->zone_label(z, zl[z]); if (!zl[z][0]) dk_sprintf(zl[z], sizeof zl[z], TX(S_ZONE), z + 1);
                need += tw(CEC_FONT_S14, zl[z]) + 16;
            }
            if (cz >= 0 && (!s_zused[cz] || !((s_zmask >> cz) & 1))) cz = -1;
            bool all = nused > 1 && s_zmask == used_mask();
            if (all) {
                x = pill(23, x, CEC_FONT_S14, TX(S_ALL), C_TXT, C_PURP, C_BG) + 4;
                if (cz >= 0) {
                    int k = (int)strlen(zl[cz]); while (k > 1 && tw(CEC_FONT_S14, zl[cz]) > 234 - x - 12) zl[cz][--k] = 0;
                    pill(23, x, CEC_FONT_S14, zl[cz], C_TXT, C_EDGE, C_BG);
                }
            } else if (x + need <= 236) {
                for (int z = 0; z < 10; z++) {
                    if (!s_zused[z]) continue;
                    bool in = (s_zmask >> z) & 1;
                    x = pill(23, x, CEC_FONT_S14, zl[z], in ? C_TXT : C_MUTE, in ? C_PURP : C_BG, C_BG) + 4;
                }
            } else {
                int chips = 0;
                for (int z = 0; z < 10; z++) if (((s_zmask >> z) & 1) && s_zused[z] && z != cz) { char nb[4]; dk_sprintf(nb, sizeof nb, "%d", z + 1); chips += tw(CEC_FONT_M11, nb) + 8; }
                bool named = false;
                if (cz >= 0) {
                    int room = 234 - x - chips - 12 - 2, full_w = tw(CEC_FONT_S14, zl[cz]), k = (int)strlen(zl[cz]);
                    if (full_w <= room || k > 6) {
                        while (k > 1 && tw(CEC_FONT_S14, zl[cz]) > room) zl[cz][--k] = 0;
                        named = k >= 6 || full_w <= room;
                    }
                    if (!named) s_zline = cz;                         /* the channel line shows the zone name */
                }
                for (int z = 0; z < 10 && x < 232; z++) {
                    if (!s_zused[z] || !((s_zmask >> z) & 1)) continue;
                    if (z == cz && named) { x = pill(23, x, CEC_FONT_S14, zl[z], C_TXT, C_PURP, C_BG) + 2; continue; }
                    char nb[4]; dk_sprintf(nb, sizeof nb, "%d", z + 1);
                    int w = tw(CEC_FONT_M11, nb) + 6;
                    rbox(24, x, w, 17, C_PURP, z == cz ? C_TXT : C_PURP, C_BG);
                    txt(CEC_FONT_M11, 27, x + 3, nb, C_TXT, C_PURP);
                    x += w + 2;
                }
            }
        }
        gfx->fill(23, 234, 6, 22, C_BG);
    }

    /* the frequency */
    /* the channel name large with the frequency under it; the frequency large when the channel has no name */
    char rn[16]; real_name(pos, rn, sizeof rn);
    fmt_big(f10, big, sizeof big, sm, sizeof sm);
    dk_sprintf(b, sizeof b, "%s|%s|%d", rn, big, sig);
    if (!fd_same(FD_FREQ, b) || full) {
        gfx->fill(48, 0, 176, 50, C_BG);
        if (rn[0]) {
            int k = (int)strlen(rn);
            while (k > 1 && tw(F_IDNAME, rn) > 168) rn[--k] = 0;
            txt(F_IDNAME, 46, 8, rn, sig ? C_RX : C_TXT, C_BG);
            fmt_f(f10, fq, sizeof fq);
            int x = txt(CEC_FONT_M16, 80, 10, fq, sig ? C_RX : C_CYAN, C_BG);
            if (s_fonts) txt(CEC_FONT_S14, 81, x + 5, "MHz", C_MUTE, C_BG);
        } else {
            txt(F_IDBIG, 46, 8, big, sig ? C_RX : C_TXT, C_BG);
            int x = 8 + tw(F_IDBIG, big);
            if (s_big) txt(CEC_FONT_M16, 76, x + 4, sm, C_MUTE, C_BG);
        }
    }
    /* scan progress widget (where the Basic Skin shows the step scale) */
    if (pos < s_nbase) dk_sprintf(b, sizeof b, "%d/%d", pos + 1, s_nbase); else dk_sprintf(b, sizeof b, "%s", TX(S_NOSCAN));
    if (!s_aud && (!fd_same(FD_PROG, b) || full)) {
        gfx->fill(48, AX - 1, AW + 4, 50, C_BG);
        gfx->fill(66, 180, 52, 1, C_CYAN);
        for (int i = 0; i <= 4; i++) gfx->fill(i % 2 ? 62 : 60, 180 + i * 13, 1, i % 2 ? 4 : 6, C_CYAN);
        int mx = 180 + (s_nbase > 1 ? (pos < s_nbase ? pos : s_nbase - 1) * 51 / (s_nbase - 1) : 0);
        gfx->fill(56, mx, 2, 12, C_AMB);
        txt(CEC_FONT_M11, 72, 178 + (56 - tw(CEC_FONT_M11, b)) / 2, b, C_CYAN, C_BG);
    }

    /* mode and channel; beside them the repeater shift and tone of the channel listened to, else the latest hit */
    char nmz[30];
    if (s_idx[pos] != 0xFFFF) dk_sprintf(nm, sizeof nm, "CH %d", s_idx[pos] % 99 + 1); else dk_sprintf(nm, sizeof nm, "Demo %d", pos + 1);
    if (s_zline >= 0) { char zn[14]; radio->zone_label(s_zline, zn); if (!zn[0]) dk_sprintf(zn, sizeof zn, TX(S_ZONE), s_zline + 1); dk_sprintf(nmz, sizeof nmz, "%s %s", zn, nm); }
    else dk_sprintf(nmz, sizeof nmz, "%s", nm);
    char rt[36]; rt[0] = 0;
    bool still = hit || !s_run || s_scan.state == CEC_SCAN_PAUSED;
    if (still && !is_am(f10)) { if (!chan_info(pos, rt, sizeof rt)) rt[0] = 0; }
    if (!rt[0] && s_nheard && !hit) { char ag[12]; age_txt(now - s_heard[0].t, ag, sizeof ag); dk_sprintf(rt, sizeof rt, TX(S_LAST), s_heard[0].name, ag); }
    dk_sprintf(b, sizeof b, "%d|%s|%d|%s", is_am(f10), nmz, hit, rt);
    if (!fd_same(FD_NAME, b) || full) {
        gfx->fill(100, 0, 240, 20, C_BG);
        int x = pill(100, 6, CEC_FONT_S14, is_am(f10) ? "AM" : "FM", C_TXT, C_TEAL, C_BG) + 6;
        x = txt(CEC_FONT_S14, 103, x, nmz, C_TXT, C_BG) + 8;
        int k = (int)strlen(rt); while (k > 1 && tw(CEC_FONT_S14, rt) > 236 - x) { rt[--k] = 0; while (k > 1 && ((uint8_t)rt[k - 1] & 0xC0) == 0x80) rt[--k] = 0; if (k > 1 && (uint8_t)rt[k - 1] >= 0xC0) rt[--k] = 0; }
        txt(CEC_FONT_S14, 103, 236 - tw(CEC_FONT_S14, rt), rt, C_MUTE, C_BG);
    }

    /* main meter */
    int key = s_sv * 4 + hit * 2 + (s_sq << 8);
    if (key != s_meter_key || full) {
        s_meter_key = key;
        tick_meter(126, s_sv, hit || s_sq, false);
        char sr[10]; s_reading(s_sv, sr, sizeof sr);
        dk_sprintf(b, sizeof b, "%d dBm", s_dbm);
        gfx->fill(124, 148, 92, 18, C_BG);
        txt(CEC_FONT_S14, 125, 150, sr, sig ? C_RX : C_TXT, C_BG);
        txt(CEC_FONT_M11, 128, 236 - tw(CEC_FONT_M11, b), b, C_TXT, C_BG);
    }

    /* two rows: the monitored channels, then the hits before the latest one */
    int nrow = 0;
    for (int k = 0; k < NMON; k++) if (s_mon[k].row >= 0 && s_mon[k].row < s_n) draw_mon(nrow++, k, now, full);
    for (int h = 1; nrow < 2; h++) {
        if (h < s_nheard && (s_heard[h].id == s_mon[0].idx || s_heard[h].id == s_mon[1].idx)) continue;      /* has its own row */
        draw_prev(nrow++, h, now, full);
    }
    for (int t = 0; t < T_N; t++) draw_tile(t, full);
}

static void apply_cfg(void)
{
    s_scan.cfg.resume = s_resume; s_scan.cfg.hang_ms = s_hang; s_scan.cfg.dwell_ms = (uint16_t)(s_hang < 3000 ? 5000 : s_hang + 2000); s_scan.cfg.settle_ms = settle_of(cec_scan_freq(&s_scan));
    s_scan.cfg.prio_interval_ms = !s_nprio ? 0 : s_mon[0].pos >= s_nbase || s_mon[1].pos >= s_nbase ? 1500 : 500;      /* a channel of another zone is mostly on another band: its checks take longer */
    for (int i = 0; s_nprio && i < s_n; i++) if ((s_list[i].flags & CEC_SCAN_PRIORITY) && is_am(s_list[i].f10)) { s_scan.cfg.prio_interval_ms += 2 * (s_air_wait ? s_air_wait : AIR_DEEP); break; }   /* leave the scan its time */
}
static void tile_change(int d, uint32_t now)
{
    switch (s_tile) {
    case T_SQL: { s_sql += d; if (s_sql < 0) s_sql = 0; if (s_sql > 9) s_sql = 9;
        cec_vfo_cfg_t c; memset(&c, 0, sizeof c); c.sql = (uint8_t)s_sql; radio->vfo_set(s_slot, &c, CEC_VF_SQL); } break;
    case T_RESUME: s_resume = (uint8_t)((s_resume + 3 + d) % 3); break;
    case T_HANG: { int h = s_hang + d * 500; s_hang = (uint16_t)(h < 500 ? 500 : h > 10000 ? 10000 : h); } break;
    case T_ZONE: zone_cycle(d); if (!s_run) cec_scan_pause(&s_scan); else cec_scan_resume(&s_scan, now); break;
    case T_PRIO: {                                              /* two monitored channels: UP steps the top row's mode, DOWN the second row's */
        if (s_mon[0].idx == 0xFFFF) break;
        bool two = s_mon[1].idx != 0xFFFF; int k = two && d < 0;
        s_mon[k].mode = (uint8_t)((s_mon[k].mode + (two ? 1 : 3 + d)) % 3);
        prio_apply(); dk_log("monitor %d mode %d", k + 1, s_mon[k].mode); } break;
    case T_TONE:
        if (s_all_am) {
            static const uint16_t W[7] = { 0, 200, 300, 400, 600, 800, 1200 };
            int i = 0; while (i < 6 && W[i] < s_air_wait) i++;
            i += d; s_air_wait = W[i < 0 ? 0 : i > 6 ? 6 : i]; dk_log("air wait %u", s_air_wait); break;
        }
        s_tone = !s_tone; tune_now(); break;
    case T_ALERT: s_alert = (s_alert + 4 + d) & 3; break;
    case T_SKIP: if (d > 0) skip_clear(); else skip_here(now); break;
    default: break;
    }
    apply_cfg();
    (void)now;
}

/* ---- the second receiver ("dual"): the monitored channel live on the other BK4829 while this one scans. Proven on the radio with the
   Dual RX Test (airband + PMR 1: clean audio, the Dock leaves the chip alone). Only for an FM channel from outside the scanned zones when every
   scanned channel is on the other chip; else the monitored channel is visited in turns. The chip is set up with the registers the radio itself
   uses there (copied once while it is tuned the normal way); no PA, mic or TX bits, no audio. Registers are volatile. */
#define DUAL_CAP_MS 500
#define DUAL_MIN (-122)                /* dBm: weaker than this is never a signal (a squelch would stay shut) */
#define FLOOR_MAX (-120)               /* dBm: the quiet level never starts above this */
#define FLOOR_INIT 12                  /* readings for the first quiet level */
#define DUAL_UP 12                     /* dB above its noise = a signal */
static bool s_sec;                     /* the second receiver is on */
static uint32_t s_dual_t, s_sec_t, s_take_t, s_nreset, s_on_t; static int s_dchip, s_hk;        /* s_hk: the monitored channel it is on now */
static bool s_back;                    /* the main receiver must go back to its channel */
static bool s_copying;                 /* tune_now called by the copying steps */
static int s_take = -1;                /* PRIORITY: the main receiver is to go to this one */
/* Per chip: its registers while it receives (copied with the radio itself tuned to s_capf) and while the radio uses the other chip.
   The VHF chip also hears UHF channels well (measured on the radio: PMR 1 from near by at -47 dBm, -40 on the UHF chip): set up as for 2 m FM,
   tuned to the UHF channel. So a UHF channel can be watched while the radio listens to another UHF channel. */
#define UHF_ON_VHF 1
#define F_CAP_VHF 14550000u
static uint16_t s_ronv[2][128], s_roffv[2][128];
#define s_ron  (s_ronv[s_dchip])
#define s_roff (s_roffv[s_dchip])
static bool s_have[2]; static uint32_t s_capf[2]; static int s_capc, s_nfchip = -1;
static bool is_uhf(uint32_t f) { return f >= 40000000u && f <= 52000000u; }
/* can chip c hear f (FM)? */
static bool can(int c, uint32_t f) { return !is_am(f) && (radio->chip_of(f) == c || (UHF_ON_VHF && c == 0 && is_uhf(f))); }
static bool reg_ok(int r) { return r != 0x00 && r != 0x02 && r != 0x0C && r != 0x30 && r != 0x36 && r != 0x3F && r < 0x7E && !(r >= 0x62 && r <= 0x6F); }
static uint16_t sec30(void) { return (uint16_t)(s_ron[0x30] & ~0x020Eu); }       /* no PA, mic ADC, TX DSP, AF DAC */
/* the copied set-up (its path and filters) fits both channels: the whole 400 - 520 MHz band, else 10 MHz */
static bool same_band(uint32_t a, uint32_t b)
{
    if (a >= 40000000u && a <= 52000000u && b >= 40000000u && b <= 52000000u) return true;
    return (a > b ? a - b : b - a) <= 1000000u;
}
/* chip c has been set up for f */
static bool fits(int c, uint32_t f) { return s_have[c] && (radio->chip_of(f) != c || same_band(f, s_capf[c])); }
static void wr_freq(uint32_t v) { radio->bk_write(s_dchip, 0x38, (uint16_t)v); radio->bk_write(s_dchip, 0x39, (uint16_t)(v >> 16)); }
static void hop(int k, uint32_t now)
{
    uint32_t base = ((uint32_t)s_ron[0x39] << 16) | s_ron[0x38];
    s_hk = k;
    if (k >= 0 && s_mon[k].pos >= 0) wr_freq(base + s_list[s_mon[k].pos].f10 - s_capf[s_dchip]);
    radio->bk_write(s_dchip, 0x30, 0); radio->bk_write(s_dchip, 0x30, sec30());
    s_sec_t = now;
}
static int next_dual(int k) { for (int i = 1; i <= NMON; i++) { int j = (k + i + NMON) % NMON; if (s_mon[j].pos >= 0 && s_mon[j].dual) return j; } return -1; }
static void second(bool on)
{
    const uint16_t *v = on ? s_ron : s_roff;
    for (int r = 0; r < 128; r++) if (reg_ok(r) && s_ron[r] != s_roff[r]) radio->bk_write(s_dchip, (uint8_t)r, v[r]);
    s_sec = on;
    if (on) {
        s_on_t = dk->millis();
        if (s_nfchip != s_dchip) { s_nfchip = s_dchip; for (int k = 0; k < NMON; k++) { s_mon[k].nfloor = 0; s_mon[k].ni = s_mon[k].lo = 0; s_mon[k].up = s_mon[k].dn = 0; s_mon[k].sq = false; } }     /* the other chip has its own noise level */
        hop(next_dual(s_hk - 1), s_on_t);
    }
    else { wr_freq(((uint32_t)s_roff[0x39] << 16) | s_roff[0x38]); radio->bk_write(s_dchip, 0x30, (uint16_t)(s_roff[0x30] & ~0x000Eu)); }
}
static int s_sit_key = -1;
/* the main receiver stays on one channel (stopped, paused, listening): then only that channel decides whether the other chip is free */
static bool sitting(void) { return !s_run || s_scan.state == CEC_SCAN_PAUSED || (s_scan.state == CEC_SCAN_HOLDING && !s_scan.in_prio); }
static int sit_key(void) { uint32_t f = cec_scan_freq(&s_scan); return sitting() && f ? 1 + radio->chip_of(f) + 2 * (mon_at(cur_pos()) + 1) : 0; }
static void dual_check(void)           /* after every change of the list, the monitored channels, or between sitting and scanning */
{
    static int8_t last = -1;
    s_sit_key = sit_key(); bool sit = s_sit_key > 0;
    int mc = -1;                                                                /* the chip the radio itself needs; -2 = both in turn */
    if (sit) mc = radio->chip_of(cec_scan_freq(&s_scan));
    else for (int i = 0; i < s_n; i++) {
        if (i >= s_nbase && (mon_at(i) < 0 || !is_am(s_list[i].f10))) continue;        /* extras: not visited, or (FM) perhaps heard by the other chip: see below */
        int h = radio->chip_of(s_list[i].f10);
        if (mc == -1) mc = h; else if (mc != h) { mc = -2; break; }
    }
    int c = mc >= 0 ? 1 - mc : -1; uint32_t f0 = 0;
    for (int k = 0; k < NMON; k++) {
        mon_t *m = &s_mon[k]; m->dual = false;
        if (m->pos < 0 || c < 0 || (sit && m->pos == cur_pos())) continue;         /* the radio itself is on it */
        uint32_t f = s_list[m->pos].f10;
        if (!can(c, f)) continue;
        if (!f0) { f0 = f; m->dual = true; }
        else if (same_band(f, f0)) m->dual = true;
    }
    s_dual_ok = f0 != 0;
    for (int k = 0; k < NMON && !sit; k++)                                      /* one left over that the radio must visit on this very chip */
        if (s_mon[k].pos >= 0 && !s_mon[k].dual && radio->chip_of(s_list[s_mon[k].pos].f10) == c) s_dual_ok = false;
    for (int k = 0; k < NMON; k++) {
        if (!s_dual_ok) s_mon[k].dual = false;
        if (s_mon[k].pos >= s_nbase && !s_mon[k].dual) s_list[s_mon[k].pos].flags &= (uint8_t)~CEC_SCAN_SKIP;      /* visited in turns again */
    }
    bool ready = s_dual_ok && fits(c, f0);
    if (s_sec && (!ready || c != s_dchip)) second(false);
    if (s_dual == 1 || s_dual == 2) s_back = true;                              /* interrupted while copying */
    if (s_dual_ok) s_dchip = c;
    s_dual = ready ? 3 : 0;
    if (s_sec) hop(next_dual(-1), dk->millis());
    s_take = -1;
    int8_t st = !s_nprio ? 0 : s_dual_ok ? 2 : 1;
    if (st != last) { last = st; if (st) dk_log("monitors %s", st == 2 ? "live on the second receiver" : "in turns"); }
}
static int n_turns(void) { int n = 0; for (int k = 0; k < NMON; k++) n += s_mon[k].pos >= 0 && !s_mon[k].dual; return n; }     /* monitored channels still visited in turns */
static bool dual_live(void) { return s_dual_ok && s_dual == 3; }
static void tune_now(void)
{
    if (!s_copying && (s_dual == 1 || s_dual == 2)) s_dual = 0;      /* the user moved on while the set-up was copied: again later */
    if (s_sec) { uint32_t nf = cec_scan_freq(&s_scan); if (nf && radio->chip_of(nf) == s_dchip) second(false); }       /* the radio needs this chip itself now */
    uint32_t f = cec_scan_freq(&s_scan);
    if (f) {
        cec_vfo_cfg_t c; memset(&c, 0, sizeof c);
        c.ch_mode = 0; c.rx_f10 = f; c.mod = is_am(f) ? 1 : 0;
        int p = cur_pos();
        if (s_tone && p < s_n && s_idx[p] != 0xFFFF) {             /* tone squelch: the channel's receive tone, else its access tone (most repeaters send it back) */
            cec_ch_t ch;
            if (radio->ch_read(s_idx[p], &ch) == 0) {
                uint16_t t = ch.rx_tone ? ch.rx_tone : ch.tx_tone;
                c.rx_tone = t; c.rx_tone_type = t ? ((ch.r15 & 0x80) ? 2 : 1) : 0;
            }
        }
        uint32_t t0 = dk->millis();
        int r = radio->vfo_set(s_slot, &c, CEC_VF_VFOMODE | CEC_VF_FREQ | CEC_VF_MOD | CEC_VF_RX_TONE);
        uint32_t d = (dk->millis() - t0) * 10u; s_tune_ms = s_tune_ms ? (s_tune_ms * 7 + d) / 8 : d + 1;
        if (r && !s_vfo_err) { s_vfo_err = r; dk_log("vfo_set %d", r); }
        s_tune_t = dk->millis();
    }
    if (f) { s_cross = s_prev_f && (is_am(f) != is_am(s_prev_f) || radio->chip_of(f) != radio->chip_of(s_prev_f)); s_prev_f = f; }
    s_conf = 0; s_spk = -1; s_sq_ms = 0; s_latch = false; s_scan.cfg.settle_ms = settle_of(f);
    s_floor_now = cur_pos() < s_n ? s_floor[cur_pos()] : FLOOR_NONE;
}

static void cfg_save(void);
static void page_show(bool on) { s_page = on; s_hsel = 0xFFFF; s_htop = 0; dk_log("heard page %s", on ? "open" : "closed"); draw_all(true); }
/* keys of the HEARD list; false = the key does its normal job (V/M) */
static bool page_key(uint8_t type, uint8_t key)
{
    if (type == EV_ENC) { hmove(key == K_ENC_CW ? 1 : -1); draw_all(false); return true; }
    if (type == EV_LONG && key == K_HASH) { s_nheard = 0; s_hsel = 0xFFFF; dk_log("heard cleared"); draw_all(false); return true; }
    if (type != EV_PRESS && type != EV_REPEAT) return true;
    switch (key) {
    case K_VM: return type != EV_PRESS;
    case K_EXIT: case K_SIDE_A: if (type == EV_PRESS) page_show(false); return true;
    case K_UP: hmove(-1); break;
    case K_DOWN: hmove(1); break;
    case K_LEFT: hmove(-HROWS); break;
    case K_RIGHT: hmove(HROWS); break;
    case K_MENU: if (type == EV_PRESS && s_nheard && heard_go(&s_heard[hsel()])) page_show(false); return true;
    default: return true;
    }
    draw_all(false); return true;
}
/* stopped: the encoder goes through all channels of the zones, those without the Scan tick after the others */
static void step_by_hand(int dir)
{
    int p = cur_pos(), n = s_nown > 0 ? s_nown : s_n;
    if (p < 0 || p >= n) p = dir > 0 ? n - 1 : 0;
    for (int i = 0; i < n; i++) { p = (p + dir + n) % n; if (p >= s_nbase || !(s_list[p].flags & CEC_SCAN_SKIP)) break; }
    s_held = -1; s_open_t = s_prov_t = s_hold_t0 = 0;
    s_scan.in_prio = 0; s_scan.was_hold_prio = 0; s_scan.settling = 0; s_scan.force_go = 0; s_scan.fresh = 0;
    s_scan.pos = p; s_scan.cur = s_list[p].f10; cec_scan_pause(&s_scan);
    tune_now();
    dk_log("by hand pos %d%s", p, p >= s_nbase ? " (no Scan tick)" : "");
}
static void on_key(uint8_t type, uint8_t key)
{
    uint32_t now = dk->millis();
    if (s_dark) {                                           /* the first key or encoder click only turns the screen back on */
        if (type == EV_PRESS || type == EV_ENC) { s_dark = false; dk_log("screen on"); dk->backlight_wake(); draw_all(true); }
        return;
    }
    if (type == EV_PRESS && key == K_SIDE_B) {             /* screen off while scanning and listening */
        s_dark = true; dk_log("screen off");
        gfx->clear(C_BG);
        if (s_lang) { txt(CEC_FONT_S14, 150, 120 - tw(CEC_FONT_S14, TX(S_SCREENOFF)) / 2, TX(S_SCREENOFF), C_TXT, C_BG);
                      txt(CEC_FONT_S11, 172, 120 - tw(CEC_FONT_S11, TX(S_ANYKEY)) / 2, TX(S_ANYKEY), C_TXT, C_BG); }
        else { gfx->text_c(150, "SCREEN OFF", oem_of(CEC_FONT_S14), C_BG, C_TXT); gfx->text_c(172, "ANY KEY WAKES", oem_of(CEC_FONT_S11), C_BG, C_TXT); }
        return;
    }
    if (s_page && page_key(type, key)) return;
    if (type == EV_ENC) {                                   /* the encoder steps through the channels by hand */
        if (!s_run || s_scan.state == CEC_SCAN_PAUSED) step_by_hand(key == K_ENC_CW ? 1 : -1);
        else { cec_scan_step(&s_scan, key == K_ENC_CW ? 1 : -1); s_open_t = 0; }
        draw_all(false); return;
    }
    if (type == EV_LONG && key == K_STAR) { mon_clear(); draw_all(false); return; }       /* hold * : no monitored channels */
    if (type != EV_PRESS && type != EV_REPEAT) return;
    switch (key) {
    case K_EXIT: if (type == EV_PRESS) { dk_log("scanner bye hits %lu", (unsigned long)s_scan.hits); dk->quit(); } return;
    case K_VM:
        s_run = !s_run;
        if (s_run) { cfg_save(); cec_scan_resume(&s_scan, now); s_rate_t = now; s_steps = 0; }
        else cec_scan_pause(&s_scan);
        dk_log("scan %s", s_run ? "start" : "stop");
        break;
    case K_MENU:
        if (!s_run) break;
        if (s_scan.state == CEC_SCAN_PAUSED) { cec_scan_resume(&s_scan, now); dk_log("resume"); }
        else if (s_scan.state == CEC_SCAN_HOLDING && s_scan.cfg.resume == CEC_SCAN_RESUME_HOLD) {
            s_scan.cfg.resume = s_resume; cec_scan_resume(&s_scan, now); dk_log("resume");
        } else if (s_scan.state == CEC_SCAN_HOLDING) { s_scan.cfg.resume = CEC_SCAN_RESUME_HOLD; dk_log("hold"); }
        else { cec_scan_pause(&s_scan); dk_log("hold here"); }
        break;
    case K_STAR: prio_set_here(); break;
    case K_SIDE_A: if (type == EV_PRESS) page_show(true); return;
    case K_HASH:
        skip_here(now); break;
    case K_1: case K_2: case K_3: case K_4: case K_5: case K_6: case K_7: case K_8: case K_9: case K_0: {
        static const uint8_t KZ[] = { [K_1] = 1, [K_2] = 2, [K_3] = 3, [K_4] = 4, [K_5] = 5, [K_6] = 6, [K_7] = 7, [K_8] = 8, [K_9] = 9, [K_0] = 10 };
        zone_toggle(KZ[key] - 1); if (!s_run) cec_scan_pause(&s_scan); else cec_scan_resume(&s_scan, now); } break;
    case K_AB: next_zone(); if (!s_run) cec_scan_pause(&s_scan); break;
    case K_LEFT: s_tile = (s_tile + T_N - 1) % T_N; break;
    case K_RIGHT: s_tile = (s_tile + 1) % T_N; break;
    case K_UP: tile_change(+1, now); break;
    case K_DOWN: tile_change(-1, now); break;
    default: return;
    }
    draw_all(false);
}

/* noise floor: each entry learns its own noise while no signal is there (a slow average, quick to go down); it is capped at
   10 dB above the quietest channel of its band, so a channel first met with a carrier on it still opens. */
static void noise_learn(int pos, int dbm)
{
    if (pos >= s_n) return;
    uint32_t f = s_list[pos].f10;
    int b = (radio->chip_of(f) & 1) * 2 + is_am(f);
    int fl = s_floor[pos];
    if (fl == FLOOR_NONE) fl = dbm;
    else if (dbm < fl) fl -= (fl - dbm + 1) / 2;
    else if (dbm < fl + CAND_DB) fl += (dbm - fl) / 8;
    if (s_bfloor[b] == FLOOR_NONE || fl < s_bfloor[b]) s_bfloor[b] = fl;
    if (fl > s_bfloor[b] + 10) fl = s_bfloor[b] + 10;
    s_floor[pos] = (int16_t)fl;
    s_floor_now = fl;
}

/* receiver audio on / off: the receiver's own audio path (rx_direct, kept off while scanning so a retune cannot click) and the
   speaker amplifier (rx_tune switches it on at every retune) */
/* the copying steps; true = busy, the scan waits */
static bool dual_setup(uint32_t now)
{
    if (s_back) { s_back = false; tune_now(); }
    if (s_dual != 1 && s_dual != 2) {
        if (!s_nprio || s_scan.state == CEC_SCAN_HOLDING || s_scan.in_prio) return false;      /* not while listening */
        uint32_t cf = cec_scan_freq(&s_scan), fw = 0; if (!cf) return false;
        int c = 1 - radio->chip_of(cf);                                        /* the chip that is free now */
        for (int k = 0; k < NMON && !fw; k++) if (s_mon[k].pos >= 0 && s_mon[k].pos != cur_pos() && can(c, s_list[s_mon[k].pos].f10)) fw = s_list[s_mon[k].pos].f10;
        if (!fw || fits(c, fw)) return false;
        s_have[c] = false; s_capc = c; s_capf[c] = radio->chip_of(fw) == c ? fw : F_CAP_VHF;
        cec_vfo_cfg_t v; memset(&v, 0, sizeof v); v.rx_f10 = s_capf[c];
        radio->vfo_set(s_slot, &v, CEC_VF_VFOMODE | CEC_VF_FREQ | CEC_VF_MOD | CEC_VF_RX_TONE);
        s_dual = 1; s_dual_t = now;
    } else if (now - s_dual_t >= DUAL_CAP_MS) {
        uint16_t *d = s_dual == 1 ? s_ronv[s_capc] : s_roffv[s_capc];
        for (int r = 0; r < 128; r++) d[r] = radio->bk_read(s_capc, (uint8_t)r);
        if (s_dual == 1) { s_dual = 2; s_copying = true; tune_now(); s_copying = false; s_dual_t = now; return true; }
        s_dual = 0; s_have[s_capc] = true; s_hk = 0;
        dual_check(); if (s_dual == 3 && !s_sec) second(true);
        s_tune_t = now; s_scan.t_tune = now; s_scan.t_prio = now; s_pass_t = 0;
        dk_log("dual live chip %d r30 %x", s_capc, s_ronv[s_capc][0x30]);
        return false;
    }
    return true;
}
static bool two_mon(int nx, int k) { return nx >= 0 && nx != k; }
/* read the monitored channel on the second receiver */
static void dual_read(uint32_t now)
{
    if (!dual_live()) return;
    uint32_t f = cec_scan_freq(&s_scan);
    if (f && radio->chip_of(f) == s_dchip) return;                                 /* the radio itself is on the monitored channel */
    if (!s_sec) { second(true); return; }
    if (radio->bk_read(s_dchip, 0x30) != sec30()) { s_nreset++; second(true); return; }      /* the Dock has set up the chip since */
    if (now - s_sec_t < 30 || now - s_on_t < 200) return;                          /* false readings right after the chip was set up */
    int k = s_hk, nx = next_dual(k);
    if (k < 0 || s_mon[k].pos < 0 || !s_mon[k].dual) { if (nx >= 0) hop(nx, now); return; }
    bool two = nx != k;
    mon_t *m = &s_mon[k];
    int db = (radio->bk_read(s_dchip, 0x67) & 0x1FF) / 2 - 160;
    /* the quiet level: the receiver gives a false low reading now and then (-150 dBm seen), so the start is the highest of some readings and
       only several lower ones in a row bring it down */
    if (m->ni < FLOOR_INIT) {
        if (!m->ni++ || db > m->nfloor) m->nfloor = (int16_t)db;
        if (m->nfloor > FLOOR_MAX) m->nfloor = FLOOR_MAX;                      /* somebody is talking already: not the quiet level */
        m->db = (int16_t)db; m->fl_t = now; if (two_mon(nx, k) && now - s_sec_t >= 70) hop(nx, now);
        return;
    }
    if (db >= m->nfloor) m->lo = 0;
    else if (++m->lo >= 3) { m->lo = 3; m->nfloor = (int16_t)(m->nfloor - (m->nfloor - db + 3) / 4); m->fl_t = now; }
    bool was = m->sq;
    bool up = db >= m->nfloor + DUAL_UP - (was ? 5 : 0) && db >= DUAL_MIN - (was ? 3 : 0);
    if (up && m->up && db < m->nfloor + 20 && now - m->up_t >= 90000) { m->nfloor = (int16_t)db; up = false; }       /* weak and without a break for so long: the noise has gone up */
    if (two) {                          /* a strong signal next door leaks in here: only the stronger one counts */
        const mon_t *o = &s_mon[nx]; uint32_t fa = s_list[m->pos].f10, fb = s_list[o->pos].f10;
        if ((fa > fb ? fa - fb : fb - fa) <= 2500u) {
            if (up && o->chk && now - o->chk < 500 && o->db >= db + 15) up = false;
            else if (up && !was && m->up && o->chk < m->up_t && m->up >= 3) m->up = 3;         /* wait until the neighbour was read since */
        }
    }
    if (up) { if (!m->up) m->up_t = now; if (m->up < 200) m->up++; m->dn = 0; }
    else { if (m->dn < 200) m->dn++; m->up = 0; if (now - m->fl_t >= 2000 && db > m->nfloor + 1) { m->nfloor++; m->fl_t = now; } }      /* the noise level may creep up again */
    if (was ? m->dn >= 4 : m->up >= (two ? 5 : 8)) m->sq = !was;
    m->db = (int16_t)db; m->chk = now;
    m->sv = (int16_t)(!m->sq || db <= -147 ? 0 : db <= -93 ? (db + 147) / 6 : 9 + (db + 93) / 10);
    if (m->sq) {
        bool fresh = !was && now - m->t > 3000;
        m->t = now;
        if (fresh) dk_log("mon%d live %d dBm noise %d", k + 1, db, m->nfloor);
        if (m->mode == 2) { if (s_run && s_take < 0 && s_scan.state != CEC_SCAN_PAUSED && !s_scan.in_prio && now - s_take_t >= 3000) { s_take = k; s_take_t = now; } }
        if (fresh && (m->mode == 1 || sitting())) {                              /* stopped: PRIORITY tells, too */
            heard_add(m->pos, m->sv);
            sig_wake();
            if (s_alert & 2) dk->beep(1800, 40);
        } else if (m->mode == 1 || sitting()) heard_touch(m->pos, m->sv);
    }
    if (two && now - s_sec_t >= 70) hop(nx, now);
}
static void on_tick(void)
{
    uint32_t now = dk->millis();
    if (now - s_tick_t >= 5 && dual_setup(now)) { s_tick_t = now; if (now - s_draw_t >= 150) { s_draw_t = now; draw_all(false); } return; }
    if (now - s_tick_t >= 5) {
        s_tick_t = now;
        if (s_nprio && sit_key() != s_sit_key) dual_check();
        dual_read(now);
        cec_slot_t si; memset(&si, 0, sizeof si);
        radio->slot_info(s_slot, &si);
        s_dbm = (int)si.rssi_raw / 2 - 160; s_sq = si.open != 0;
        if (si.squelch != s_sql) s_sql = si.squelch;
        { cec_radio_info_t ri; memset(&ri, 0, sizeof ri); radio->radio_info(&ri);
          s_sv = ri.s_level <= 9 ? ri.s_level : 9 + ri.plus / 10; if (ri.s_level >= 10 && s_sv < 10) s_sv = 10;
          /* the meter moves only with the squelch open (on an empty channel the receiver's reading jumps about while scanning);
             from the RSSI on the usual scale (S9 = -93 dBm, 6 dB per S unit) when the radio's own meter says nothing */
          int rs = s_dbm <= -147 ? 0 : s_dbm <= -93 ? (s_dbm + 147) / 6 : 9 + (s_dbm + 93) / 10;
          if (rs > s_sv) s_sv = rs;
          if (!s_sq) s_sv = 0; }
        int pos = cur_pos();
        bool settled = now - s_tune_t >= s_scan.cfg.settle_ms;
        if (settled) noise_learn(pos, s_dbm);
        s_above = s_floor_now == FLOOR_NONE ? 0 : s_dbm - s_floor_now;
        bool known = settled && s_floor_now != FLOOR_NONE;
        (void)known;
        bool cand = s_sq && now - s_tune_t >= 15;   /* the radio's squelch only (its RSSI jumps about while scanning); counted from when it opens */
        if (cand && !s_sq_ms) { s_sq_ms = (uint16_t)(now - s_tune_t > 60000 ? 60000 : now - s_tune_t); dk_log("sq open %s %u ms", is_am(cec_scan_freq(&s_scan)) ? "AM" : "FM", s_sq_ms); }
        if (cand) s_conf++; else s_conf = 0;
        bool am = is_am(cec_scan_freq(&s_scan));
        if (s_conf >= CONFIRM && !s_latch) {
            s_latch = true;
            if (!am && !s_cross && s_run && s_scan.state == CEC_SCAN_SCANNING && pos < s_n && s_sq_ms + 30 >= s_settle && s_sq_ms < 1200 &&
                s_sq_ms / 10 > s_late[pos]) { s_late[pos] = (uint8_t)(s_sq_ms / 10); dk_log("learn fm pos %d %u ms", pos, s_sq_ms); }   /* a late FM opener */
            if ((am || s_cross) && s_run && s_scan.state == CEC_SCAN_SCANNING) {
                if (pos < s_n && s_sq_ms < 1200 && s_sq_ms / 10 > s_late[pos]) { s_late[pos] = (uint8_t)(s_sq_ms / 10); dk_log("learn pos %d %u ms", pos, s_sq_ms); }
                s_scan.cfg.settle_ms = 0;                      /* open: stop now, no need to wait the rest */
            }
        }
        /* the monitored channel: its state at the end of each check (or all the time while the radio sits on it) */
        int mk = mon_at(pos);
        bool mon = mk >= 0;
        if (mon) {
            mon_t *m = &s_mon[mk];
            m->db = (int16_t)s_dbm;
            bool scanning = s_run && s_scan.state == CEC_SCAN_SCANNING;
            if ((scanning && s_latch) || now - s_tune_t >= s_scan.cfg.settle_ms) {
                bool was = m->sq && now - m->chk < 4000;
                m->chk = now; m->sq = s_sq || (scanning && s_latch); m->sv = (int16_t)s_sv;
                if (m->sq) m->t = now;
                if (m->sq && !was && scanning && m->mode == 1) {           /* WATCH: tell, but do not stop */
                    dk_log("watch active %d dBm", s_dbm); heard_add(pos, s_sv);
                    sig_wake();
                    if (s_alert & 2) dk->beep(1800, 40);
                } else if (m->sq && scanning && m->mode == 1) heard_touch(pos, s_sv);
            }
        }
        if (s_run) {
            /* the radio's own squelch decides (its level, tones, its muting); a hit needs it open for CONFIRM readings in a row */
            /* stage 1 (fast): something above the channel's noise -> stop provisionally; stage 2: the radio's own squelch must open
               within PROV_MS, else go on at once. The radio's squelch then rules the hold (and the audio). */
            if (s_held >= 0 && s_scan.state == CEC_SCAN_SCANNING && !s_scan.in_prio && !s_scan.was_hold_prio) s_held = -1;      /* moved on */
            bool back = s_held >= 0 && s_scan.state == CEC_SCAN_SCANNING && !s_scan.in_prio;                                  /* just back from a look */
            if (back && s_latch) s_scan.cfg.settle_ms = 0;                                                       /* still there: listen on at once */
            int open = back ? s_latch : s_scan.state == CEC_SCAN_SCANNING ? (am || s_cross ? s_latch : s_conf >= CONFIRM) :      /* AM: a weak signal flutters the squelch, one opening counts */
                       (s_prov_t ? 1 : s_sq);
            bool was_prio = s_scan.in_prio;
            uint32_t el0 = now - s_tune_t; uint16_t op0 = s_sq_ms;      /* of the visit that may end now */
            /* Listening to a station: one receiver, so every look at the monitored channel cuts its audio (on airband for up to half a
               second). Look only every LOOK_MON ms then, and not in a pause (the look would end the hold and lose the reply).
               While scanning the normal interval applies. */
            bool holding = s_scan.state == CEC_SCAN_HOLDING && !s_scan.in_prio;
            bool look = holding && s_nprio;
            if (dual_live()) {          /* no visits to these: only a signal there (PRIORITY) sends the main receiver over, at once */
                if (s_take >= 0 && s_scan.in_prio && s_scan.prio_pos == s_mon[s_take].pos) s_take = -1;
                for (int k = 0; k < NMON; k++) if (s_mon[k].dual && s_mon[k].pos >= s_nbase) {
                    if (s_take == k || (s_scan.in_prio && s_scan.prio_pos == s_mon[k].pos)) s_list[s_mon[k].pos].flags &= (uint8_t)~CEC_SCAN_SKIP;
                    else s_list[s_mon[k].pos].flags |= CEC_SCAN_SKIP;
                }
                if (s_take >= 0 && !s_scan.in_prio) {
                    s_scan.t_prio = now - 60000u; look = false;
                    if (s_scan.state == CEC_SCAN_SCANNING) { s_scan.cfg.settle_ms = 0; open = 0; }
                } else if (!n_turns()) { if (!s_scan.in_prio) s_scan.t_prio = now; look = false; }
            }
            if (look) {
                bool due = s_sq && now - s_look_t >= LOOK_MON;
                s_scan.t_prio = due ? now - 60000u : now;
            }
            if (mon && s_mon[mk].mode == 1 && s_scan.state == CEC_SCAN_SCANNING) open = 0;      /* WATCH never stops the scan */
            int ev = cec_scan_tick(&s_scan, now, open);
            if ((ev & CEC_SCAN_RETUNE) && am && (s_sq_ms || s_dbm >= -98)) {   /* diagnosis: an airband channel left although something was there */
                char lf[16]; fmt_f(s_list[pos].f10, lf, sizeof lf); dk_log("air left %s %d dBm opened %u ms now %d", lf, s_dbm, s_sq_ms, s_sq); }
            if (ev & CEC_SCAN_RETUNE) {
                tune_now(); s_tune_t = now; s_steps++;
                /* back from a quiet priority check while scanning: the engine returns to the entry it had just finished and would wait on it
                   again; with a wait longer than the priority interval it would never get past it. Go straight on. */
                if (was_prio && !s_scan.in_prio && !s_scan.was_hold_prio) s_scan.cfg.settle_ms = 0;
                if (was_prio && !s_scan.in_prio && s_scan.was_hold_prio && s_held >= 0 && s_scan.cfg.settle_ms < BACK_WAIT) s_scan.cfg.settle_ms = BACK_WAIT;
            }
            if (ev & CEC_SCAN_WRAPPED) { if (s_pass_t) s_pass_ms = now - s_pass_t; s_pass_t = now; s_pass++; if (s_pass_ms) dk_log("pass %lu %lu ms", (unsigned long)s_pass, (unsigned long)s_pass_ms); }
            if (ev & CEC_SCAN_HIT) s_look_t = now;
            if (was_prio && !s_scan.in_prio && now - s_monlog_t >= 4000) { s_monlog_t = now; dk_log("mon check %d dBm opened %u ms waited %lu", s_dbm, op0, (unsigned long)el0); }
            if (holding && s_scan.in_prio && mon_at(s_scan.prio_pos) >= 0 && !s_mon[mon_at(s_scan.prio_pos)].dual) { s_look_t = now; dk_log("look at monitor"); }
            if (ev & CEC_SCAN_HIT) s_prov_t = now ? now : 1;
            if (s_prov_t && s_scan.state == CEC_SCAN_SCANNING) s_prov_t = 0;
            if (s_prov_t && s_sq) {
                s_prov_t = 0;
                sig_wake();
                if (s_alert & 2) dk->beep(1400, 40);   /* the radio's own backlight timer turns the screen off while nothing is heard; a new signal wakes it */
                s_open_t = now; s_peak = s_sv;
                if (!s_scan.in_prio) s_held = cur_pos();
                char f[16]; fmt_f(cec_scan_freq(&s_scan), f, sizeof f);
                dk_log("hit pos %ld %s %d dBm +%d dB", (long)cur_pos(), f, s_dbm, s_above);
            } else if (s_prov_t && now - s_prov_t >= (am || s_cross ? AIR_PROV_MS : PROV_MS)) {
                s_prov_t = 0; if (s_scan.hits) s_scan.hits--;
                cec_scan_resume(&s_scan, now);
                s_misses++;
            }
            /* back from a priority check while holding: still on the same signal (no new hit, no alert) */
            if (!s_open_t && !s_prov_t && s_scan.state == CEC_SCAN_HOLDING && !s_scan.in_prio && s_sq) { s_open_t = s_hold_t0 ? s_hold_t0 : now; }
            if (s_open_t) { if (!s_hold_t0) s_hold_t0 = s_open_t; }
            if (s_scan.state == CEC_SCAN_SCANNING && !s_scan.in_prio) s_hold_t0 = 0;
            if (s_open_t) {
                if (s_scan.state == CEC_SCAN_SCANNING) s_open_t = 0;          /* resumed: the hit is over */
                else { if (s_sv > s_peak) s_peak = s_sv; heard_add(cur_pos(), s_peak); }
            }
        }
    }
    if (now - s_rate_t >= 2000) {
        if (s_run) { s_rate10 = s_steps * 10000u / (now - s_rate_t); dk_log("rate %lu.%lu ch/s", (unsigned long)(s_rate10 / 10), (unsigned long)(s_rate10 % 10));
            if (dual_live()) dk_log("dual %d / %d dBm noise %d / %d resets %lu", s_mon[0].db, s_mon[1].db, s_mon[0].nfloor, s_mon[1].nfloor, (unsigned long)s_nreset);
            dk_log("noise %d %d %d %d %d %d", s_floor[0], s_floor[1], s_floor[2], s_floor[3], s_floor[4], s_floor[5]); }
        { cec_radio_info_t ri; memset(&ri, 0, sizeof ri); radio->radio_info(&ri); cec_slot_t si; memset(&si, 0, sizeof si); radio->slot_info(s_slot, &si);
          cec_vfo_cfg_t c; radio->vfo_get(s_slot, &c);
          dk_log("dbg slot %d f %lu open %d rssi %d sql %d | ri cur %d rx %d sq %d rssi %d", s_slot, (unsigned long)c.rx_f10, si.open, si.rssi_raw, si.squelch, ri.cur, ri.rx_vfo, ri.sq_open, ri.rssi_raw); }
        s_rate_t = now; s_steps = 0;
    }
    if (now - s_draw_t >= 150) { s_draw_t = now; draw_all(false); }
    aud_tick(now);
    bar_tick(now);
}

/* the tiles' settings, kept by the Dock with the package; written only when changed, at scan start and at the end (flash) */
static void save1(const char *key, int32_t v) { int i = dk->cfg_find(key); if (i >= 0 && dk->cfg_get(i) != v) { int r = dk->cfg_set(i, v); dk_log("save %s %ld%s", key, (long)v, r ? " FAILED" : ""); } }
static int32_t load1(const char *key, int32_t def) { int i = dk->cfg_find(key); return i >= 0 ? dk->cfg_get(i) : def; }
static void cfg_save(void)
{
    save1("resume", s_resume); save1("hang", s_hang); save1("airwait", s_air_wait); save1("alert", s_alert); save1("tone", s_tone);
    if (!s_demo) { save1("zones", s_zmask); save1("prio", s_mon[0].idx); save1("prio2", s_mon[1].idx); save1("mode1", s_mon[0].mode); save1("mode2", s_mon[1].mode); }
}
static void cfg_load(void)
{
    s_resume = (uint8_t)load1("resume", s_resume); s_hang = (uint16_t)load1("hang", s_hang); s_air_wait = (uint16_t)load1("airwait", 0);
    s_alert = load1("alert", s_alert); s_tone = load1("tone", 0) != 0;
    s_mon[0].idx = (uint16_t)load1("prio", 0xFFFF); s_mon[1].idx = (uint16_t)load1("prio2", 0xFFFF);
    for (int k = 0; k < NMON; k++) {                                   /* 3 = never saved: up to 0.32 both channels had one mode */
        int32_t v = load1(k ? "mode2" : "mode1", 3); if (v < 0 || v > 2) v = load1("pmode", 0);
        s_mon[k].mode = s_mon[k].idx == 0xFFFF ? 0 : (uint8_t)v;
    }
    radio->ch_used(s_zused);
    uint16_t m = (uint16_t)(load1("zones", 0) & used_mask());          /* a zone emptied since is left out */
    if (m) { s_zmask = m; for (int z = 0; z < 10; z++) if ((m >> z) & 1) { s_zone = s_zcur = z; break; } load_list(); }
    else { s_zone = -1; next_zone(); }
    dk_log("settings resume %d hang %u air %u alert %d tone %d zones %u", s_resume, s_hang, s_air_wait, s_alert, s_tone, s_zmask);
}
/* EXIT while the scan is stopped on a signal (confirmed) or held with MENU: the radio stays on that channel. Else it goes back as it was */
static int stay_pos(void)
{
    if (!s_run || s_prov_t || (s_scan.state != CEC_SCAN_HOLDING && s_scan.state != CEC_SCAN_PAUSED)) return -1;
    int p = cur_pos();
    return p >= 0 && p < s_n && s_idx[p] != 0xFFFF ? p : -1;
}
static void on_exit(void)
{
    if (s_aok) scope->af_end();
    if (s_sec) second(false);
    cfg_save();
    int sp = stay_pos();
    if (s_orig_ok) {                                   /* the slot back as it was: VFO frequency / mode, or its zone and channel */
        radio->vfo_set(s_slot, &s_orig, CEC_VF_VFOMODE | CEC_VF_FREQ | CEC_VF_MOD | CEC_VF_NARROW | CEC_VF_OFFSET | CEC_VF_DIR | CEC_VF_STEP | CEC_VF_RX_TONE);
        if (s_orig.ch_mode && sp < 0) radio->vfo_set(s_slot, &s_orig, CEC_VF_ZONE | CEC_VF_CH);      /* CEC_VF_CH enters channel mode; with CEC_VF_VFOMODE it fails (-1): before 0.36 the radio stayed in VFO mode */
    }
    if (sp >= 0) {                                     /* stopped on a signal or held: leave the radio on that memory channel, so its own PTT answers
                                                          with the channel's shift and tones. Only the selection changes, never a channel */
        cec_vfo_cfg_t c = s_orig; c.ch_mode = 1; c.zone = (uint8_t)(s_idx[sp] / ZCH); c.ch = (uint16_t)(s_idx[sp] % ZCH);
        radio->vfo_set(s_slot, &c, CEC_VF_ZONE | CEC_VF_CH);
    }
    cec_vfo_cfg_t v;
    if (radio->vfo_get(s_slot, &v) == 0) dk_log("bye %s ch_mode %d zone %d ch %d f %lu", sp >= 0 ? "stay" : "as before", v.ch_mode, v.zone, v.ch, (unsigned long)v.rx_f10);
}

static void on_event(uint32_t ev, uint32_t arg) { (void)arg; if (ev == CEC_AE_RESUME) draw_all(true); }

static const cec_app_cb_t CB = { .key = on_key, .tick = on_tick, .exit = on_exit, .event = on_event };

const void *dock_main(int entry)
{
    (void)entry;
    dk_modules();
    if (!radio) { dk_log("no radio module"); }
    s_fonts = font && font->h.ver >= 2 && font->open_std(&F_S11, CEC_FONT_S11) && font->open_std(&F_S14, CEC_FONT_S14) &&
              font->open_std(&F_S20, CEC_FONT_S20) && font->open_std(&F_M11, CEC_FONT_M11) && font->open_std(&F_M16, CEC_FONT_M16) &&
              font->open_std(&F_M26, CEC_FONT_M26);
    s_big = font && font->open_asset(&F_BIG, ASSET_BIG_OFF);
    s_nfont = font && font->open_asset(&F_NAME, ASSET_NAME_OFF);
    { int32_t lg = load1("lang", 0);                         /* other languages need the accented fonts, else English */
      if (s_fonts && lg >= 1 && lg <= 3 && font->open_asset(&F_L11, ASSET_L11_OFF) && font->open_asset(&F_L14, ASSET_L14_OFF)) s_lang = (uint8_t)lg; }
    dk_log("fonts %s big %d lang %d", s_fonts ? "std" : "oem", s_big, s_lang);
    radio->rx_off();
    if (audio) audio->rx_direct(RXD_NORMAL);
    { cec_radio_info_t ri; memset(&ri, 0, sizeof ri); radio->radio_info(&ri); s_slot = ri.cur > 2 ? 0 : ri.cur; }
    s_orig_ok = radio->vfo_get(s_slot, &s_orig) == 0;
    s_sql = s_orig_ok ? s_orig.sql : 4;
    aud_init();
    cfg_load();
    cec_scan_pause(&s_scan);
    tune_now();
    draw_all(true);
    dk_log("scanner start slot %d sql %d ch_mode %d zone %d ch %d", s_slot, s_sql, s_orig.ch_mode, s_orig.zone, s_orig.ch);
    return &CB;
}
