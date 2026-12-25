// KixCube360 - community fork of HarissaCube for the Xbox 360
// Copyright (C) 2026 Mohamed Aymen
// SPDX-License-Identifier: GPL-2.0-only
#include "xb_menu.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../core/common/cx_log.h"
#include "../../core/common/cx_png.h"
#include "../../core/common/cx_version.h"
#include "xb_flags.h"
#include "xb_lang.h"
#include "xb_ui.h"

struct UiAnim
{
    float value, last;
    int live;
};

static float anim_step(UiAnim *a, float target, int restart)
{
    float now = UiTime(), dt = now - a->last;
    a->last = now;
    if (restart || !a->live || dt > 0.3f || dt < 0.0f)
    {
        a->value = target;
        a->live = 1;
        return target;
    }
    {
        float k = dt * 16.0f;
        if (k > 1.0f) k = 1.0f;
        a->value += (target - a->value) * k;
        if (fabsf(target - a->value) < 0.25f) a->value = target;
    }
    return a->value;
}

static void selection_bar_side(float x, float y, float w, float h, int right)
{
    UiRoundRect(x, y, w, h, 12, D3DCOLOR_ARGB(78, 28, 196, 214), D3DCOLOR_ARGB(54, 28, 196, 214));
    UiRoundRing(x, y, w, h, 12, 1.0f, D3DCOLOR_ARGB(60, 104, 232, 240));
    UiRoundRect(right ? x + w - 11 : x + 7, y + h * 0.25f, 4, h * 0.5f, 2, UI_COL_ACCENT_HI, UI_COL_ACCENT);
}

static void selection_bar(float x, float y, float w, float h) { selection_bar_side(x, y, w, h, 0); }

static float paragraph(int font, float size, float x, float y, float w, int maxLines, D3DCOLOR color, const char *text)
{
    char buf[1024];
    int lines = UiTextWrap(font, size, w, maxLines, text, buf, sizeof(buf));
    float lineH = size * 1.35f;
    UiText(font, size, x, y + lineH * 0.5f, color, buf, UI_LEFT);
    return lines * lineH;
}

static void heading(float x, float cy, const char *text)
{
    UiText(UI_BOLD, 15, x, cy, UI_COL_ACCENT_HI, text, UI_LEFT);
}

void UiMenuClear(UiMenu *m, const char *title, const char *footer)
{
    memset(m, 0, sizeof(*m));
    strncpy(m->title, title, sizeof(m->title) - 1);
    strncpy(m->footer, footer, sizeof(m->footer) - 1);
}

int UiMenuAdd(UiMenu *m, const char *label, const char *value)
{
    if (m->count >= UI_MENU_MAX) return -1;
    strncpy(m->label[m->count], label, sizeof(m->label[0]) - 1);
    strncpy(m->value[m->count], value ? value : "", sizeof(m->value[0]) - 1);
    return m->count++;
}

static float draw_value(float right, float cy, const char *value, int selected)
{
    size_t n = strlen(value);
    D3DCOLOR text = selected ? UI_COL_TEXT : UI_COL_TEXT2;
    if (n >= 4 && value[0] == '<' && value[1] == ' ' && value[n - 1] == '>' && value[n - 2] == ' ')
    {
        char inner[64];
        float cw = UiTextWidth(UI_BOLD, 30, UI_CH_RCHEVRON), x = right;
        D3DCOLOR chev = selected ? UI_COL_ACCENT_HI : UI_COL_TEXT3;
        size_t k = n - 4 < sizeof(inner) - 1 ? n - 4 : sizeof(inner) - 1;
        memcpy(inner, value + 2, k);
        inner[k] = 0;
        UiText(UI_BOLD, 30, x, cy - 1, chev, UI_CH_RCHEVRON, UI_RIGHT);
        x -= cw + 10;
        x -= UiText(selected ? UI_BOLD : UI_REGULAR, 21, x, cy, text, inner, UI_RIGHT);
        x -= 10;
        UiText(UI_BOLD, 30, x, cy - 1, chev, UI_CH_LCHEVRON, UI_RIGHT);
        return x - cw;
    }
    return right - UiText(UI_REGULAR, 21, right, cy, text, value, UI_RIGHT);
}

static float value_width(const char *value, int selected)
{
    size_t n = strlen(value);
    if (n >= 4 && value[0] == '<' && value[1] == ' ' && value[n - 1] == '>' && value[n - 2] == ' ')
    {
        char inner[64];
        size_t k = n - 4 < sizeof(inner) - 1 ? n - 4 : sizeof(inner) - 1;
        memcpy(inner, value + 2, k);
        inner[k] = 0;
        return 2 * (UiTextWidth(UI_BOLD, 30, UI_CH_RCHEVRON) + 10) + UiTextWidth(selected ? UI_BOLD : UI_REGULAR, 21, inner);
    }
    return UiTextWidth(UI_REGULAR, 21, value);
}

static void controls_draw(const UiMenu *m);

void UiMenuDraw(const UiMenu *m)
{
    static UiAnim sel;
    static char lastTitle[128];
    static int lastCount;
    const float w = 660, head = 100, foot = 78;
    float rowH = m->count > 0 && (UI_HEIGHT - 40 - head - 18 - foot) / m->count < 48 ? (UI_HEIGHT - 40 - head - 18 - foot) / m->count : 48;
    float h = head + m->count * rowH + 18 + foot, x = (UI_WIDTH - w) * 0.5f, y = (UI_HEIGHT - h) * 0.5f, sy;
    int i, restart = strcmp(lastTitle, m->title) != 0 || lastCount != m->count, rtl = LangRtl();
    if (m->page == UI_PAGE_CONTROLS)
    {
        controls_draw(m);
        lastTitle[0] = 0;
        return;
    }
    strncpy(lastTitle, m->title, sizeof(lastTitle) - 1);
    lastCount = m->count;
    UiDim();
    UiPanel(x, y, w, h, 22);
    UiText(UI_BOLD, 30, rtl ? x + w - 40 : x + 40, y + 50, UI_COL_TEXT, m->title, rtl ? UI_RIGHT : UI_LEFT);
    UiRoundRect(rtl ? x + w - 70 : x + 40, y + 74, 30, 4, 2, UI_COL_ACCENT_HI, UI_COL_ACCENT);
    sy = anim_step(&sel, y + head + m->sel * rowH, restart);
    if (m->count) selection_bar_side(x + 18, sy + 3, w - 36, rowH - 6, rtl);
    for (i = 0; i < m->count; i++)
    {
        float cy = y + head + i * rowH + rowH * 0.5f;
        int s = i == m->sel;
        if (rtl)
        {
            UiText(s ? UI_BOLD : UI_REGULAR, 22, x + w - 44, cy, s ? UI_COL_TEXT : UI_COL_TEXT2, m->label[i], UI_RIGHT);
            if (m->value[i][0]) draw_value(x + 40 + value_width(m->value[i], s), cy, m->value[i], s);
            continue;
        }
        UiText(s ? UI_BOLD : UI_REGULAR, 22, x + 44, cy, s ? UI_COL_TEXT : UI_COL_TEXT2, m->label[i], UI_LEFT);
        if (m->value[i][0]) draw_value(x + w - 40, cy, m->value[i], s);
    }
    UiRect(x + 24, y + h - foot, w - 48, 1, UI_COL_LINE);
    UiFooter(rtl ? x + w - 40 - UiFooterWidth(m->footer) : x + 40, y + h - foot * 0.5f, m->footer);
}

void UiMenuNavigate(UiMenu *m, WORD down)
{
    if (!m->count) return;
    if (down & XINPUT_GAMEPAD_DPAD_UP) m->sel = (m->sel + m->count - 1) % m->count;
    if (down & XINPUT_GAMEPAD_DPAD_DOWN) m->sel = (m->sel + 1) % m->count;
}

enum { S_CPU = 0, S_CLOCK, S_RTSKIP, S_AUDIO, S_FPS, S_DEBUG, S_LOG, S_GRAPHICS, S_CONTROLS, S_LANGUAGE, S_VIEW, S_ART_DL, S_ART_ALL, S_DISC,
       S_SAVE_ALL };
enum { G_PRESET = 0, G_FORMAT, G_ZOOM, G_POSX, G_POSY, G_RESET, G_BRIGHT, G_VSYNC, G_FPS30, G_TEXFILTER, G_SMOOTH, G_FXAA, G_SHARPEN, G_BLUR,
       G_SCREEN, G_BACK };
static int s_gRow[UI_MENU_MAX];

struct GfxPreset { int name; int texFilter, filter, fxaa, sharpen, blur, screen; };
static const GfxPreset s_presets[4] = {
    { T_PRESET_ORIGINAL, 0, 0, 0, 0, 0, 0 },
    { T_PRESET_ENHANCED, 0, 0, 1, 1, 0, 0 },
    { T_PRESET_SMOOTH, 2, 0, 1, 0, 1, 0 },
    { T_PRESET_CRT, 0, 0, 0, 0, 0, 2 },
};

static int current_preset(const Config *c)
{
    int i;
    for (i = 0; i < 4; i++)
    {
        const GfxPreset *p = &s_presets[i];
        if (c->texFilter == p->texFilter && c->filter == p->filter && c->fxaa == p->fxaa && c->sharpen == p->sharpen &&
            c->blur == p->blur && c->screen == p->screen)
            return i;
    }
    return -1;
}

static void preset_apply(Config *c, int i)
{
    const GfxPreset *p = &s_presets[i];
    c->texFilter = p->texFilter;
    c->filter = p->filter;
    c->fxaa = p->fxaa;
    c->sharpen = p->sharpen;
    c->blur = p->blur;
    c->screen = p->screen;
}

static int screen_is_crt(const Config *c) { return c->screen == 2 || c->screen == 3; }

static int s_graphicsPage;
static int s_perGame;
static int s_browser;
static char s_langPath[160];

static const char *onoff(int v) { return Tr(v ? T_ON : T_OFF); }

void SettingsSetLangFile(const char *path)
{
    strncpy(s_langPath, path ? path : "", sizeof(s_langPath) - 1);
    s_langPath[sizeof(s_langPath) - 1] = 0;
}

void LanguageChange(Config *c, int lang)
{
    LangSet(lang);
    strcpy(c->lang, LangCode(lang));
    if (s_langPath[0] && !ConfigWriteLang(s_langPath, c->lang)) CX_WARN("[lang] cannot write %s", s_langPath);
    CX_INFO("[lang] menus in %s", c->lang);
}

static void settings_values(UiMenu *m, const Config *c)
{
    if (s_graphicsPage)
    {
        static const int bright[3] = { T_NORMAL, T_LIGHTER, T_MUCH_LIGHTER };
        static const int vsync[3] = { T_OFF, T_ON, T_VSYNC_STRICT };
        static const int tex[3] = { T_FILTER_GAME, T_FILTER_NEAREST, T_FILTER_BILINEAR };
        static const int lvl[3] = { T_OFF, T_LOW, T_HIGH };
        static const int blr[3] = { T_OFF, T_SOFT, T_STRONG };
        static const int scr[6] = { T_SCREEN_NONE, T_SCANLINES, T_CRT, T_CRT_CURVED, T_LCD_GRID, T_LIGHT_SCANLINES };
        int i, pr = current_preset(c);
        for (i = 0; i < m->count; i++)
        {
            char *v = m->value[i];
            switch (s_gRow[i])
            {
            case G_PRESET: sprintf(v, "< %s >", pr < 0 ? Tr(T_CUSTOM) : Tr(s_presets[pr].name)); break;
            case G_FORMAT: sprintf(v, "< %s >", Tr(c->widescreen ? T_ASPECT_WIDE : c->stretch ? T_ASPECT_STRETCH : T_ASPECT_43)); break;
            case G_ZOOM: sprintf(v, "< %d%% >", c->zoom); break;
            case G_POSX: sprintf(v, "< %+d >", c->offsetX); break;
            case G_POSY: sprintf(v, "< %+d >", c->offsetY); break;
            case G_BRIGHT: sprintf(v, "< %s >", Tr(bright[c->brightness < 0 || c->brightness > 2 ? 0 : c->brightness])); break;
            case G_VSYNC: sprintf(v, "< %s >", Tr(vsync[c->vsync < 0 || c->vsync > 2 ? 1 : c->vsync])); break;
            case G_FPS30: sprintf(v, "< %s >", onoff(c->fps30)); break;
            case G_TEXFILTER: sprintf(v, "< %s >", Tr(tex[c->texFilter < 0 || c->texFilter > 2 ? 0 : c->texFilter])); break;
            case G_SMOOTH: sprintf(v, "< %s >", onoff(!c->filter)); break;
            case G_FXAA: sprintf(v, "< %s >", onoff(c->fxaa)); break;
            case G_SHARPEN: sprintf(v, "< %s >", Tr(lvl[c->sharpen < 0 || c->sharpen > 2 ? 0 : c->sharpen])); break;
            case G_BLUR: sprintf(v, "< %s >", Tr(blr[c->blur < 0 || c->blur > 2 ? 0 : c->blur])); break;
            case G_SCREEN: sprintf(v, "< %s >", Tr(scr[c->screen < 0 || c->screen > 5 ? 0 : c->screen])); break;
            default: v[0] = 0; break;
            }
        }
        return;
    }
    {
        static const int fps[4] = { T_OFF, T_FPS_ONLY, T_FPS_CPU, T_FPS_ALL };
        int i, custom = 0, pr = current_preset(c);
        sprintf(m->value[S_CPU], "< %s >", Tr(c->jit ? T_RECOMPILER : T_INTERPRETER));
        if (c->cpuClock > 0) sprintf(m->value[S_CLOCK], "< %d%% >", c->cpuClock);
        else sprintf(m->value[S_CLOCK], "< %s >", Tr(T_AUTO));
        if (c->rtSkip > 0) sprintf(m->value[S_RTSKIP], "< %d/%d >", c->rtSkip, c->rtSkip + 1);
        else sprintf(m->value[S_RTSKIP], "< %s >", Tr(c->rtSkip < 0 ? T_AUTO : T_OFF));
        sprintf(m->value[S_AUDIO], "< %d ms >", c->audioMs);
        sprintf(m->value[S_FPS], "< %s >", Tr(fps[c->showFps < 0 || c->showFps > 3 ? 0 : c->showFps]));
        sprintf(m->value[S_DEBUG], "< %s >", onoff(c->debugPanel));
        sprintf(m->value[S_LOG], "< %s >", Tr(c->logMode == 1 ? T_LOG_ERRORS : c->logMode == 2 ? T_OFF : T_LOG_FULL));
        strcpy(m->value[S_GRAPHICS], pr < 0 ? Tr(T_CUSTOM) : Tr(s_presets[pr].name));
        for (i = 0; i < 4; i++) custom |= !cx_padmap_is_default(&c->padMap[i]);
        strcpy(m->value[S_CONTROLS], Tr(custom ? T_CUSTOM : T_DEFAULT));
        sprintf(m->value[S_LANGUAGE], "< %s >", Tr(T_LANG_NAME));
        sprintf(m->value[S_VIEW], "< %s >", Tr(c->listView == 1 ? T_VIEW_LIST : T_VIEW_COVERS));
        sprintf(m->value[S_ART_DL], "< %s >", onoff(c->artDownload));
        sprintf(m->value[S_DISC], "< %s >", Tr(c->discSpeed ? T_DISC_ACCURATE : T_DISC_FAST));
    }
}

static void settings_main(UiMenu *m, const Config *c)
{
    s_graphicsPage = 0;
    UiMenuClear(m, Tr(s_perGame ? T_SETTINGS : T_SETTINGS_ALL), Tr(T_FOOT_SELECT));
    UiMenuAdd(m, Tr(T_CPU_NEXT), "");
    UiMenuAdd(m, Tr(T_CPU_CLOCK), "");
    UiMenuAdd(m, Tr(T_RTSKIP), "");
    UiMenuAdd(m, Tr(T_AUDIO_MARGIN), "");
    UiMenuAdd(m, Tr(T_SHOW_FPS), "");
    UiMenuAdd(m, Tr(T_DEBUG_MODE), "");
    UiMenuAdd(m, Tr(T_LOG), "");
    UiMenuAdd(m, Tr(T_GRAPHICS), "");
    UiMenuAdd(m, Tr(T_CONTROLS), "");
    UiMenuAdd(m, Tr(T_LANGUAGE), "");
    UiMenuAdd(m, Tr(T_GAMES_VIEW), "");
    UiMenuAdd(m, Tr(T_ART_DOWNLOADS), "");
    UiMenuAdd(m, Tr(T_ART_ALL), "");
    UiMenuAdd(m, Tr(T_DISC_SPEED), "");
    UiMenuAdd(m, Tr(T_SAVE_ALL), "");
    if (s_perGame) UiMenuAdd(m, Tr(T_SAVE_GAME), "");
    UiMenuAdd(m, Tr(T_BACK), "");
    settings_values(m, c);
}

static void graphics_row(UiMenu *m, int id, int text)
{
    s_gRow[m->count] = id;
    UiMenuAdd(m, Tr(text), "");
}

static void settings_graphics_keep(UiMenu *m, const Config *c, int keep)
{
    int i;
    s_graphicsPage = 1;
    UiMenuClear(m, Tr(T_GRAPHICS), Tr(T_FOOT_SELECT));
    graphics_row(m, G_PRESET, T_PRESET);
    graphics_row(m, G_FORMAT, T_ASPECT);
    graphics_row(m, G_ZOOM, T_PIC_SIZE);
    graphics_row(m, G_POSX, T_PIC_LR);
    graphics_row(m, G_POSY, T_PIC_UD);
    graphics_row(m, G_RESET, T_RESET_PICTURE);
    graphics_row(m, G_BRIGHT, T_BRIGHTNESS);
    graphics_row(m, G_VSYNC, T_VSYNC);
    if (g_cfgFps30Avail) graphics_row(m, G_FPS30, T_FPS30);
    graphics_row(m, G_TEXFILTER, T_TEXFILTER);
    graphics_row(m, G_SMOOTH, T_SMOOTH_SCALING);
    if (!screen_is_crt(c))
    {
        graphics_row(m, G_FXAA, T_FXAA);
        graphics_row(m, G_SHARPEN, T_SHARPEN);
        graphics_row(m, G_BLUR, T_BLUR);
    }
    graphics_row(m, G_SCREEN, T_SCREEN_EFFECT);
    graphics_row(m, G_BACK, T_BACK);
    for (i = 0; i < m->count; i++)
        if (s_gRow[i] == keep) m->sel = i;
    settings_values(m, c);
}

static void settings_graphics(UiMenu *m, const Config *c) { settings_graphics_keep(m, c, -1); }

enum { C_STICK = 64, C_CSTICK, C_INVERT, C_DEAD, C_RANGE, C_RUMBLE, C_RESET, C_BACK, C_EXT, C_ORIENT, C_POINTER, C_NSTICK, C_PTRMODE, C_TILT };
#define C_COUNT 20
static int ctl_is_button(int item) { return item < 64; }
#define CAPTURE_MS 5000

struct ControlsState
{
    Config *c;
    int wii;
    int player;
    int capturing;
    int capItem, capAdd, capReleased;
    DWORD capStart;
    char msg[160];
    DWORD msgAt;
};
static ControlsState s_ctl;

static const int s_ctlOrder[C_COUNT] = {
    CX_GC_A, CX_GC_B, CX_GC_X, CX_GC_Y, CX_GC_Z, CX_GC_START, CX_GC_L, CX_GC_R,
    CX_GC_DUP, CX_GC_DDOWN, CX_GC_DLEFT, CX_GC_DRIGHT, C_RUMBLE, C_RESET, C_BACK,
    C_STICK, C_CSTICK, C_INVERT, C_DEAD, C_RANGE,
};
static int s_wItem[40], s_wCol[40];
static float s_wRow[40];
static int s_wN;

static int ctl_ext(void)
{
    int e = s_ctl.c ? s_ctl.c->wiiExt[s_ctl.player] : CX_WII_EXT_NONE;
    return e >= 0 && e < CX_WII_EXT_COUNT ? e : CX_WII_EXT_NONE;
}

static void wii_add(int item, int col, float row)
{
    s_wItem[s_wN] = item;
    s_wCol[s_wN] = col;
    s_wRow[s_wN] = row;
    s_wN++;
}

static void wii_layout(void)
{
    int ext = ctl_ext(), k;
    s_wN = 0;
    if (ext == CX_WII_EXT_CLASSIC)
    {
        for (k = 0; k < 8; k++) wii_add(CX_WII_CC_A + k, 0, (float)k);
        for (k = 0; k < 4; k++) wii_add(CX_WII_CC_UP + k, 1, (float)k);
        wii_add(CX_WII_CC_PLUS, 1, 4);
        wii_add(CX_WII_CC_MINUS, 1, 5);
        wii_add(CX_WII_CC_HOME, 1, 6);
        wii_add(C_EXT, 2, 0);
        wii_add(C_RUMBLE, 2, 1);
        wii_add(C_RESET, 2, 2);
        wii_add(C_BACK, 2, 3);
        return;
    }
    {
        static const int remote[8] = { CX_WII_A, CX_WII_B, CX_WII_1, CX_WII_2, CX_WII_PLUS, CX_WII_MINUS, CX_WII_HOME, CX_WII_SHAKE };
        for (k = 0; k < 8; k++) wii_add(remote[k], 0, (float)k);
    }
    for (k = 0; k < 4; k++) wii_add(CX_WII_UP + k, 1, (float)k);
    if (ext == CX_WII_EXT_NUNCHUK)
    {
        wii_add(CX_WII_NC, 1, 4);
        wii_add(CX_WII_NZ, 1, 5);
        wii_add(CX_WII_NSHAKE, 1, 6);
        wii_add(C_RUMBLE, 1, 7);
        wii_add(C_TILT, 0, 8);
        wii_add(C_EXT, 2, 0);
        wii_add(C_POINTER, 2, 1);
        wii_add(C_PTRMODE, 2, 2);
        wii_add(C_INVERT, 2, 3);
        wii_add(C_NSTICK, 2, 4);
        wii_add(C_RESET, 2, 5);
        wii_add(C_BACK, 2, 6);
        return;
    }
    wii_add(C_RUMBLE, 1, 5);
    wii_add(C_RESET, 1, 6);
    wii_add(C_BACK, 1, 7);
    wii_add(C_EXT, 2, 0);
    wii_add(C_ORIENT, 2, 1);
    wii_add(C_POINTER, 2, 2);
    wii_add(C_PTRMODE, 2, 3);
    wii_add(C_INVERT, 2, 4);
    wii_add(C_TILT, 2, 5);
}

static int ctl_count(void)
{
    if (!s_ctl.wii) return C_COUNT;
    wii_layout();
    return s_wN;
}

static int ctl_item(int i)
{
    if (i < 0 || i >= ctl_count()) i = 0;
    return s_ctl.wii ? s_wItem[i] : s_ctlOrder[i];
}

static float wii_picture_row(void)
{
    float r = 0;
    int k;
    wii_layout();
    for (k = 0; k < s_wN; k++)
        if (s_wCol[k] == 2 && s_wRow[k] + 1 > r) r = s_wRow[k] + 1;
    return r;
}

static CxPadMap *ctl_map(Config *c) { return s_ctl.wii ? &c->wiiMap[s_ctl.player] : &c->padMap[s_ctl.player]; }
static const char *ctl_button_label(int item)
{
    if (!s_ctl.wii) return TrGc(item);
    switch (item)
    {
    case CX_WII_UP: return Tr(T_DIR_UP);
    case CX_WII_DOWN: return Tr(T_DIR_DOWN);
    case CX_WII_LEFT: return Tr(T_DIR_LEFT);
    case CX_WII_RIGHT: return Tr(T_DIR_RIGHT);
    case CX_WII_SHAKE: return Tr(T_WII_SHAKE);
    case CX_WII_NSHAKE: return Tr(T_NUNCHUK_SHAKE);
    case CX_WII_CC_UP: return Tr(T_GC_DUP);
    case CX_WII_CC_DOWN: return Tr(T_GC_DDOWN);
    case CX_WII_CC_LEFT: return Tr(T_GC_DLEFT);
    case CX_WII_CC_RIGHT: return Tr(T_GC_DRIGHT);
    }
    return cx_wiimap_label(item);
}

#define CTL_X 70.0f
#define CTL_Y 55.0f
#define CTL_W 1140.0f
#define CTL_H 610.0f
#define CTL_ROW 40.0f
#define CTL_TOP 150.0f
#define CTL_COLW 352.0f
#define CTL_GAP 20.0f

static void ctl_place(int item, int *col, float *row)
{
    if (s_ctl.wii)
    {
        int k;
        wii_layout();
        for (k = 0; k < s_wN; k++)
            if (s_wItem[k] == item)
            {
                *col = s_wCol[k];
                *row = s_wRow[k];
                return;
            }
        *col = 0;
        *row = 0;
        return;
    }
    if (item < CX_GC_DUP)
    {
        *col = 0;
        *row = (float)item;
        return;
    }
    switch (item)
    {
    case CX_GC_DUP: *col = 1; *row = 0; return;
    case CX_GC_DDOWN: *col = 1; *row = 1; return;
    case CX_GC_DLEFT: *col = 1; *row = 2; return;
    case CX_GC_DRIGHT: *col = 1; *row = 3; return;
    case C_RUMBLE: *col = 1; *row = 5; return;
    case C_RESET: *col = 1; *row = 6; return;
    case C_BACK: *col = 1; *row = 7; return;
    case C_STICK: *col = 2; *row = 0; return;
    case C_CSTICK: *col = 2; *row = 1; return;
    case C_INVERT: *col = 2; *row = 2; return;
    case C_DEAD: *col = 2; *row = 3; return;
    default: *col = 2; *row = 4; return;
    }
}

static float ctl_col_x(int col) { return CTL_X + 24 + col * (CTL_COLW + CTL_GAP); }
static float ctl_row_y(float row) { return CTL_Y + CTL_TOP + row * CTL_ROW; }

static void controls_open(UiMenu *m, Config *c)
{
    UiMenuClear(m, Tr(T_CONTROLS), "");
    m->page = UI_PAGE_CONTROLS;
    s_ctl.wii = g_menuWiiGame;
    m->count = ctl_count();
    m->sel = 0;
    s_ctl.c = c;
    s_ctl.capturing = 0;
    s_ctl.msg[0] = 0;
    if (s_ctl.player < 0 || s_ctl.player > 3) s_ctl.player = 0;
}

static void ctl_note(const char *text)
{
    strncpy(s_ctl.msg, text, sizeof(s_ctl.msg) - 1);
    s_ctl.msg[sizeof(s_ctl.msg) - 1] = 0;
    s_ctl.msgAt = GetTickCount();
}

static int ctl_read(CxPadInput *in)
{
    XINPUT_STATE st;
    if (UiFrontPad(&st) < 0) return 0;
    in->buttons = st.Gamepad.wButtons;
    in->lt = st.Gamepad.bLeftTrigger;
    in->rt = st.Gamepad.bRightTrigger;
    in->lx = st.Gamepad.sThumbLX;
    in->ly = st.Gamepad.sThumbLY;
    in->rx = st.Gamepad.sThumbRX;
    in->ry = st.Gamepad.sThumbRY;
    return 1;
}

static int controls_capture(void)
{
    CxPadInput in;
    u32 src = 0;
    CxPadMap *map = ctl_map(s_ctl.c);
    int i;
    char note[160];
    if (ctl_read(&in))
    {
        if (in.buttons & XINPUT_GAMEPAD_BACK)
        {
            s_ctl.capturing = 0;
            ctl_note(Tr(T_CANCELLED));
            return SET_NONE;
        }
        src = cx_padmap_sources(&in);
    }
    if (!s_ctl.capReleased)
    {
        if (!src)
        {
            s_ctl.capReleased = 1;
            s_ctl.capStart = GetTickCount();
        }
        return SET_NONE;
    }
    if (GetTickCount() - s_ctl.capStart >= CAPTURE_MS)
    {
        s_ctl.capturing = 0;
        ctl_note(Tr(T_NO_INPUT));
        return SET_NONE;
    }
    if (!src) return SET_NONE;
    for (i = 0; i < CX_SRC_COUNT; i++)
        if (src & (1u << i)) break;
    if (s_ctl.capAdd) map->src[s_ctl.capItem] |= 1u << i;
    else map->src[s_ctl.capItem] = 1u << i;
    s_ctl.capturing = 0;
    _snprintf(note, sizeof(note) - 1, Tr(s_ctl.capAdd ? T_INPUT_ADDED : T_INPUT_SET), ctl_button_label(s_ctl.capItem), TrSource(i));
    note[sizeof(note) - 1] = 0;
    ctl_note(note);
    return SET_CHANGED;
}

static int controls_input(UiMenu *m, Config *c, WORD down)
{
    CxPadMap *map;
    int item, dir, col, i;
    float row;
    s_ctl.c = c;
    map = ctl_map(c);
    if (s_ctl.capturing) return controls_capture();
    item = ctl_item(m->sel);
    dir = (down & XINPUT_GAMEPAD_DPAD_RIGHT) ? 1 : (down & XINPUT_GAMEPAD_DPAD_LEFT) ? -1 : 0;
    UiMenuNavigate(m, down);
    if ((down & XINPUT_GAMEPAD_B) || (item == C_BACK && (down & XINPUT_GAMEPAD_A)))
    {
        settings_main(m, c);
        m->sel = S_CONTROLS;
        return SET_NONE;
    }
    if (down & (XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_RIGHT_SHOULDER))
    {
        s_ctl.player = (s_ctl.player + ((down & XINPUT_GAMEPAD_RIGHT_SHOULDER) ? 1 : 3)) % 4;
        return SET_NONE;
    }
    if ((down & (UI_BTN_LT | UI_BTN_RT)) && !g_menuWiiGame)
    {
        s_ctl.wii = !s_ctl.wii;
        m->count = ctl_count();
        m->sel = 0;
        return SET_NONE;
    }
    if (ctl_is_button(item))
    {
        if (down & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_Y))
        {
            s_ctl.capturing = 1;
            s_ctl.capItem = item;
            s_ctl.capAdd = (down & XINPUT_GAMEPAD_A) ? 0 : 1;
            s_ctl.capReleased = 0;
            s_ctl.capStart = GetTickCount();
            return SET_NONE;
        }
        if (down & XINPUT_GAMEPAD_X)
        {
            map->src[item] = 0;
            return SET_CHANGED;
        }
    }
    if (item == C_RESET && (down & XINPUT_GAMEPAD_A))
    {
        if (s_ctl.wii) cx_wiimap_default(map, c->wiiSideways && ctl_ext() == CX_WII_EXT_NONE);
        else cx_padmap_default(map);
        ctl_note(Tr(T_DEFAULT_CONTROLS));
        return SET_CHANGED;
    }
    if (item == C_RUMBLE && (dir || (down & XINPUT_GAMEPAD_A)))
    {
        c->rumble = !c->rumble;
        return SET_CHANGED;
    }
    if (s_ctl.wii && item >= C_EXT && (dir || (down & XINPUT_GAMEPAD_A)))
    {
        static const int sticks[3] = { CX_STICK_RIGHT, CX_STICK_LEFT, CX_STICK_NONE };
        if (!dir) dir = 1;
        if (item == C_EXT)
        {
            {
                int n = CX_WII_EXT_COUNT + 1, v = c->wiiExtAuto[s_ctl.player] ? 0 : c->wiiExt[s_ctl.player] + 1;
                v = (v + dir + n) % n;
                c->wiiExtAuto[s_ctl.player] = v == 0;
                if (v) c->wiiExt[s_ctl.player] = v - 1;
            }
            ConfigNormalize(c);
            m->count = ctl_count();
            for (i = 0; i < m->count; i++)
                if (ctl_item(i) == C_EXT) m->sel = i;
        }
        else if (item == C_PTRMODE) map->ptrAbs = !map->ptrAbs;
        else if (item == C_ORIENT)
        {
            c->wiiSideways = !c->wiiSideways;
            ConfigNormalize(c);
        }
        else
        {
            int *v = item == C_POINTER ? &map->stick : item == C_TILT ? &map->tilt : &map->cstick, k = 0;
            while (k < 3 && sticks[k] != *v) k++;
            *v = sticks[(k + dir + 3) % 3];
        }
        return SET_CHANGED;
    }
    if (item >= C_STICK && item <= C_RANGE && (dir || (down & XINPUT_GAMEPAD_A)))
    {
        if (!dir) dir = 1;
        if (item == C_STICK) map->stick = (map->stick + dir + CX_STICK_COUNT) % CX_STICK_COUNT;
        else if (item == C_CSTICK)
        {
            static const int order[3] = { CX_STICK_RIGHT, CX_STICK_LEFT, CX_STICK_NONE };
            int k = 0;
            while (k < 3 && order[k] != map->cstick) k++;
            map->cstick = order[(k + dir + 3) % 3];
        }
        else if (item == C_INVERT) map->invert = (map->invert + dir + 4) & 3;
        else if (item == C_DEAD)
        {
            map->deadzone += dir * 1000;
            if (map->deadzone < 0) map->deadzone = 0;
            if (map->deadzone > 16000) map->deadzone = 16000;
        }
        else
        {
            map->range += dir * 10;
            if (map->range < 50) map->range = 50;
            if (map->range > 150) map->range = 150;
        }
        return SET_CHANGED;
    }
    if (dir && (s_ctl.wii ? item < C_EXT : item < C_STICK))
    {
        int best = m->sel;
        float bestD = 1e9f;
        ctl_place(item, &col, &row);
        col = (col + dir + 3) % 3;
        for (i = 0; i < ctl_count(); i++)
        {
            int c2;
            float r2, d;
            ctl_place(ctl_item(i), &c2, &r2);
            d = r2 > row ? r2 - row : row - r2;
            if (c2 == col && d < bestD)
            {
                bestD = d;
                best = i;
            }
        }
        m->sel = best;
    }
    return SET_NONE;
}

static void ctl_hints(u32 mask, char *out, size_t size)
{
    static const char *const glyph[CX_SRC_COUNT] = {
        "A", "B", "X", "Y", "LB", "RB", "LT", "RT", "START", "DPAD", "DPAD", "DPAD", "DPAD",
        "LS", "RS", "LS", "LS", "LS", "LS", "RS", "RS", "RS", "RS",
    };
    static const int label[CX_SRC_COUNT] = {
        -1, -1, -1, -1, -1, -1, -1, -1, -1, T_DIR_UP, T_DIR_DOWN, T_DIR_LEFT, T_DIR_RIGHT,
        T_CLICK, T_CLICK, T_DIR_UP, T_DIR_DOWN, T_DIR_LEFT, T_DIR_RIGHT, T_DIR_UP, T_DIR_DOWN, T_DIR_LEFT, T_DIR_RIGHT,
    };
    int pass, i;
    out[0] = 0;
    for (pass = 0; pass < 2; pass++)
        for (i = 0; i < CX_SRC_COUNT; i++)
        {
            char item[96];
            size_t len = strlen(out);
            int labelled = label[i] >= 0;
            if (!(mask & (1u << i)) || labelled != pass) continue;
            if (labelled) _snprintf(item, sizeof(item) - 1, "%s:%s", glyph[i], Tr(label[i]));
            else strcpy(item, glyph[i]);
            item[sizeof(item) - 1] = 0;
            if (len + strlen(item) + 2 > size) return;
            if (len) strcat(out, pass ? "|" : "/");
            strcat(out, item);
        }
}

static void ctl_value_text(int item, const CxPadMap *map, char *out)
{
    const char *sticks[CX_STICK_COUNT] = { Tr(T_STICK_LEFT), Tr(T_STICK_RIGHT), Tr(T_STICK_DPAD), Tr(T_OFF) };
    const char *inverts[4] = { Tr(T_OFF), "X", "Y", Tr(T_X_AND_Y) };
    if (item == C_RUMBLE) sprintf(out, "< %s >", onoff(s_ctl.c ? s_ctl.c->rumble : 1));
    else if (item == C_PTRMODE) sprintf(out, "< %s >", Tr(map->ptrAbs ? T_ABSOLUTE : T_RELATIVE));
    else if (item == C_ORIENT)
        sprintf(out, "< %s >", Tr(!s_ctl.c || s_ctl.c->wiiSideways ? T_SIDEWAYS : T_UPRIGHT));
    else if (item == C_EXT)
    {
        static const int names[CX_WII_EXT_COUNT] = { T_EXT_NONE, T_NUNCHUK, T_CLASSIC };
        if (s_ctl.c && s_ctl.c->wiiExtAuto[s_ctl.player]) sprintf(out, "< %s: %s >", Tr(T_AUTO), Tr(names[ctl_ext()]));
        else sprintf(out, "< %s >", Tr(names[ctl_ext()]));
    }
    else if (item == C_POINTER || item == C_NSTICK || item == C_TILT)
    {
        int v = item == C_POINTER ? map->stick : item == C_TILT ? map->tilt : map->cstick;
        sprintf(out, "< %s >", Tr(v == CX_STICK_LEFT ? T_STICK_LEFT : v == CX_STICK_RIGHT ? T_STICK_RIGHT : T_OFF));
    }
    else if (item == C_STICK) sprintf(out, "< %s >", sticks[map->stick >= 0 && map->stick < CX_STICK_COUNT ? map->stick : 0]);
    else if (item == C_CSTICK) sprintf(out, "< %s >", sticks[map->cstick >= 0 && map->cstick < CX_STICK_COUNT ? map->cstick : 1]);
    else if (item == C_INVERT) sprintf(out, "< %s >", inverts[map->invert & 3]);
    else if (item == C_DEAD) sprintf(out, "< %d%% >", (map->deadzone * 100 + 16383) / 32767);
    else if (item == C_RANGE) sprintf(out, "< %d%% >", map->range);
    else out[0] = 0;
}

static D3DCOLOR pad_rgb(int r, int g, int b) { return D3DCOLOR_ARGB(255, r, g, b); }

static int pad_shape(int item, float *x, float *y, float *w, float *h, float *r)
{
    static const float circles[][4] = {
        { CX_GC_A, 76.0f, 25.0f, 5.0f }, { CX_GC_B, 67.5f, 31.0f, 2.8f }, { CX_GC_X, 84.0f, 21.0f, 2.8f },
        { CX_GC_Y, 74.0f, 16.0f, 2.8f }, { CX_GC_START, 50.0f, 24.0f, 2.0f },
        { C_STICK, 23.0f, 25.0f, 6.0f }, { C_INVERT, 23.0f, 25.0f, 6.0f }, { C_DEAD, 23.0f, 25.0f, 6.0f },
        { C_RANGE, 23.0f, 25.0f, 6.0f }, { C_CSTICK, 63.0f, 42.0f, 4.6f },
    };
    static const float boxes[][6] = {
        { CX_GC_DUP, 34.8f, 34.5f, 3.4f, 3.6f, 0.8f }, { CX_GC_DDOWN, 34.8f, 41.7f, 3.4f, 3.6f, 0.8f },
        { CX_GC_DLEFT, 31.2f, 38.1f, 3.6f, 3.6f, 0.8f }, { CX_GC_DRIGHT, 38.2f, 38.1f, 3.6f, 3.6f, 0.8f },
        { CX_GC_L, 9.0f, 1.0f, 24.0f, 6.0f, 2.8f }, { CX_GC_R, 67.0f, 1.0f, 24.0f, 6.0f, 2.8f },
        { CX_GC_Z, 69.0f, 8.0f, 16.0f, 3.6f, 1.8f },
    };
    int i;
    for (i = 0; i < (int)(sizeof(circles) / sizeof(circles[0])); i++)
        if ((int)circles[i][0] == item)
        {
            *x = circles[i][1] - circles[i][3];
            *y = circles[i][2] - circles[i][3];
            *w = *h = circles[i][3] * 2;
            *r = circles[i][3];
            return 1;
        }
    for (i = 0; i < (int)(sizeof(boxes) / sizeof(boxes[0])); i++)
        if ((int)boxes[i][0] == item)
        {
            *x = boxes[i][1];
            *y = boxes[i][2];
            *w = boxes[i][3];
            *h = boxes[i][4];
            *r = boxes[i][5];
            return 1;
        }
    return 0;
}

static void draw_gc_pad(float ox, float oy, float s, int hiItem, int blink)
{
    const D3DCOLOR body = pad_rgb(98, 88, 160), body2 = pad_rgb(72, 64, 128), dark = pad_rgb(46, 44, 56);
    const D3DCOLOR shoulder = pad_rgb(150, 146, 178);
    float x, y, w, h, r;
#define PU(v) ((v) * s)
    UiRoundRect(ox + PU(9), oy + PU(1), PU(24), PU(9), PU(2.8f), shoulder, shoulder);
    UiRoundRect(ox + PU(67), oy + PU(1), PU(24), PU(9), PU(2.8f), shoulder, shoulder);
    UiShadow(ox + PU(4), oy + PU(6), PU(92), PU(50), PU(10), 18, UI_COL_SHADOW);
    UiRoundRect(ox + PU(6), oy + PU(20), PU(26), PU(36), PU(13), body, body2);
    UiRoundRect(ox + PU(68), oy + PU(20), PU(26), PU(36), PU(13), body, body2);
    UiRoundRect(ox + PU(4), oy + PU(7), PU(92), PU(32), PU(13), pad_rgb(116, 106, 182), body);
    UiRoundRect(ox + PU(30), oy + PU(28), PU(40), PU(20), PU(8), body, body2);
    UiRoundRect(ox + PU(69), oy + PU(8), PU(16), PU(3.6f), PU(1.8f), pad_rgb(150, 130, 230), pad_rgb(110, 90, 200));
    UiText(UI_BOLD, PU(2.8f), ox + PU(77), oy + PU(9.8f), UI_COL_TEXT, "Z", UI_CENTER);
    UiCircle(ox + PU(23), oy + PU(25), PU(6), pad_rgb(54, 52, 66));
    UiCircle(ox + PU(23), oy + PU(25), PU(4.2f), pad_rgb(196, 198, 206));
    UiRoundRect(ox + PU(31.2f), oy + PU(38.1f), PU(10.6f), PU(3.6f), PU(0.8f), dark, dark);
    UiRoundRect(ox + PU(34.8f), oy + PU(34.5f), PU(3.4f), PU(10.8f), PU(0.8f), dark, dark);
    UiCircle(ox + PU(50), oy + PU(24), PU(2), pad_rgb(200, 202, 210));
    UiCircle(ox + PU(63), oy + PU(42), PU(4.6f), pad_rgb(54, 52, 66));
    UiCircle(ox + PU(63), oy + PU(42), PU(3.0f), pad_rgb(236, 196, 40));
    UiCircle(ox + PU(76), oy + PU(25), PU(5), pad_rgb(40, 168, 120));
    UiText(UI_BOLD, PU(4.6f), ox + PU(76), oy + PU(25), UI_COL_TEXT, "A", UI_CENTER);
    UiCircle(ox + PU(67.5f), oy + PU(31), PU(2.8f), pad_rgb(214, 54, 54));
    UiText(UI_BOLD, PU(3.0f), ox + PU(67.5f), oy + PU(31), UI_COL_TEXT, "B", UI_CENTER);
    UiCircle(ox + PU(84), oy + PU(21), PU(2.8f), pad_rgb(200, 202, 212));
    UiText(UI_BOLD, PU(3.0f), ox + PU(84), oy + PU(21), pad_rgb(60, 60, 70), "X", UI_CENTER);
    UiCircle(ox + PU(74), oy + PU(16), PU(2.8f), pad_rgb(200, 202, 212));
    UiText(UI_BOLD, PU(3.0f), ox + PU(74), oy + PU(16), pad_rgb(60, 60, 70), "Y", UI_CENTER);
    if (pad_shape(hiItem, &x, &y, &w, &h, &r))
    {
        float on = blink ? 0.5f + 0.5f * sinf(UiTime() * 12.566f) : 1.0f, pad = 3.0f;
        int a = (int)(255 * on);
        x = ox + PU(x);
        y = oy + PU(y);
        w = PU(w);
        h = PU(h);
        r = PU(r);
        if (blink)
        {
            UiShadow(x - 2, y - 2, w + 4, h + 4, r + 2, 16, D3DCOLOR_ARGB((int)(200 * on), 104, 232, 240));
            UiRoundRect(x, y, w, h, r, D3DCOLOR_ARGB((int)(190 * on), 104, 232, 240), D3DCOLOR_ARGB((int)(190 * on), 28, 196, 214));
        }
        UiRoundRing(x - pad, y - pad, w + pad * 2, h + pad * 2, r + pad, 2.5f, D3DCOLOR_ARGB(a, 170, 156, 255));
    }
#undef PU
}

static void wii_box(float ox, float oy, float s, int sideways, float x, float y, float w, float h, float *bx, float *by,
                    float *bw, float *bh)
{
    if (sideways)
    {
        *bx = ox + y * s;
        *by = oy + (24 - x - w) * s;
        *bw = h * s;
        *bh = w * s;
    }
    else
    {
        *bx = ox + x * s;
        *by = oy + y * s;
        *bw = w * s;
        *bh = h * s;
    }
}

static int wii_shape(int item, int sideways, float *x, float *y, float *w, float *h, float *r)
{
    static const float shapes[][6] = {
        { CX_WII_A, 8.0f, 27.0f, 8.0f, 8.0f, 4.0f }, { CX_WII_B, 24.2f, 24.0f, 3.0f, 12.0f, 1.4f },
        { CX_WII_MINUS, 4.0f, 44.0f, 4.0f, 4.0f, 2.0f }, { CX_WII_HOME, 9.6f, 43.6f, 4.8f, 4.8f, 2.4f },
        { CX_WII_PLUS, 16.0f, 44.0f, 4.0f, 4.0f, 2.0f }, { CX_WII_1, 9.0f, 67.0f, 6.0f, 6.0f, 3.0f },
        { CX_WII_2, 9.0f, 77.0f, 6.0f, 6.0f, 3.0f }, { CX_WII_SHAKE, 0.0f, 0.0f, 24.0f, 100.0f, 6.0f },
        { CX_WII_UP, 10.0f, 10.0f, 4.0f, 4.2f, 0.8f }, { CX_WII_DOWN, 10.0f, 17.8f, 4.0f, 4.2f, 0.8f },
        { CX_WII_LEFT, 5.8f, 14.0f, 4.2f, 4.0f, 0.8f }, { CX_WII_RIGHT, 14.0f, 14.0f, 4.2f, 4.0f, 0.8f },
    };
    int i;
    if (sideways)
    {
        if (item == CX_WII_UP) item = CX_WII_RIGHT;
        else if (item == CX_WII_DOWN) item = CX_WII_LEFT;
        else if (item == CX_WII_LEFT) item = CX_WII_UP;
        else if (item == CX_WII_RIGHT) item = CX_WII_DOWN;
    }
    for (i = 0; i < (int)(sizeof(shapes) / sizeof(shapes[0])); i++)
        if ((int)shapes[i][0] == item)
        {
            *x = shapes[i][1];
            *y = shapes[i][2];
            *w = shapes[i][3];
            *h = shapes[i][4];
            *r = shapes[i][5];
            return 1;
        }
    return 0;
}

static void draw_wii_remote(float ox, float oy, float s, int sideways, int hiItem, int blink)
{
    const D3DCOLOR white = pad_rgb(238, 240, 244), white2 = pad_rgb(204, 208, 216), grey = pad_rgb(170, 174, 184);
    const D3DCOLOR dark = pad_rgb(64, 66, 76), blue = pad_rgb(90, 160, 230);
    float x, y, w, h, r, bx, by, bw, bh;
    int k;
#define WBOX(X, Y, W, H) wii_box(ox, oy, s, sideways, X, Y, W, H, &bx, &by, &bw, &bh)
    WBOX(24.2f, 24.0f, 3.0f, 12.0f);
    UiRoundRect(bx, by, bw, bh, 1.4f * s, grey, white2);
    WBOX(0, 0, 24, 100);
    UiShadow(bx, by, bw, bh, 6 * s, 18, UI_COL_SHADOW);
    UiRoundRect(bx, by, bw, bh, 6 * s, white, white2);
    WBOX(5.8f, 14.0f, 12.4f, 4.0f);
    UiRoundRect(bx, by, bw, bh, 0.8f * s, dark, dark);
    WBOX(10.0f, 9.8f, 4.0f, 12.4f);
    UiRoundRect(bx, by, bw, bh, 0.8f * s, dark, dark);
    WBOX(8.0f, 27.0f, 8.0f, 8.0f);
    UiCircle(bx + bw * 0.5f, by + bh * 0.5f, 4.0f * s, pad_rgb(214, 216, 224));
    UiText(UI_BOLD, 4.6f * s, bx + bw * 0.5f, by + bh * 0.5f, dark, "A", UI_CENTER);
    WBOX(4.0f, 44.0f, 4.0f, 4.0f);
    UiCircle(bx + bw * 0.5f, by + bh * 0.5f, 2.0f * s, pad_rgb(214, 216, 224));
    UiText(UI_BOLD, 3.0f * s, bx + bw * 0.5f, by + bh * 0.5f, dark, "-", UI_CENTER);
    WBOX(9.6f, 43.6f, 4.8f, 4.8f);
    UiCircle(bx + bw * 0.5f, by + bh * 0.5f, 2.4f * s, blue);
    WBOX(16.0f, 44.0f, 4.0f, 4.0f);
    UiCircle(bx + bw * 0.5f, by + bh * 0.5f, 2.0f * s, pad_rgb(214, 216, 224));
    UiText(UI_BOLD, 3.0f * s, bx + bw * 0.5f, by + bh * 0.5f, dark, "+", UI_CENTER);
    WBOX(9.0f, 67.0f, 6.0f, 6.0f);
    UiCircle(bx + bw * 0.5f, by + bh * 0.5f, 3.0f * s, pad_rgb(214, 216, 224));
    UiText(UI_BOLD, 3.6f * s, bx + bw * 0.5f, by + bh * 0.5f, dark, "1", UI_CENTER);
    WBOX(9.0f, 77.0f, 6.0f, 6.0f);
    UiCircle(bx + bw * 0.5f, by + bh * 0.5f, 3.0f * s, pad_rgb(214, 216, 224));
    UiText(UI_BOLD, 3.6f * s, bx + bw * 0.5f, by + bh * 0.5f, dark, "2", UI_CENTER);
    for (k = 0; k < 4; k++)
    {
        WBOX(5.0f + k * 4.4f, 92.0f, 1.6f, 1.6f);
        UiCircle(bx + bw * 0.5f, by + bh * 0.5f, 0.8f * s, k == s_ctl.player ? blue : grey);
    }
    if (wii_shape(hiItem, sideways, &x, &y, &w, &h, &r))
    {
        float on = blink ? 0.5f + 0.5f * sinf(UiTime() * 12.566f) : 1.0f, pad = 3.0f;
        int a = (int)(255 * on);
        WBOX(x, y, w, h);
        r *= s;
        if (blink)
        {
            UiShadow(bx - 2, by - 2, bw + 4, bh + 4, r + 2, 16, D3DCOLOR_ARGB((int)(200 * on), 104, 232, 240));
            if (hiItem != CX_WII_SHAKE)
                UiRoundRect(bx, by, bw, bh, r, D3DCOLOR_ARGB((int)(190 * on), 104, 232, 240), D3DCOLOR_ARGB((int)(190 * on), 28, 196, 214));
        }
        UiRoundRing(bx - pad, by - pad, bw + pad * 2, bh + pad * 2, r + pad, 2.5f, D3DCOLOR_ARGB(a, 170, 156, 255));
    }
#undef WBOX
}

static int nunchuk_shape(int item, float *x, float *y, float *w, float *h, float *r)
{
    static const float shapes[][6] = {
        { CX_WII_NC, 12.4f, 2.4f, 5.2f, 5.2f, 2.6f }, { CX_WII_NZ, 6.0f, 9.0f, 18.0f, 5.0f, 2.0f },
        { C_NSTICK, 8.0f, 19.0f, 14.0f, 14.0f, 7.0f }, { CX_WII_NSHAKE, 3.0f, 0.0f, 24.0f, 70.0f, 12.0f },
    };
    int i;
    for (i = 0; i < (int)(sizeof(shapes) / sizeof(shapes[0])); i++)
        if ((int)shapes[i][0] == item)
        {
            *x = shapes[i][1], *y = shapes[i][2], *w = shapes[i][3], *h = shapes[i][4], *r = shapes[i][5];
            return 1;
        }
    return 0;
}

static void draw_outline(float x, float y, float w, float h, float r, int blink, int fill)
{
    float on = blink ? 0.5f + 0.5f * sinf(UiTime() * 12.566f) : 1.0f, pad = 3.0f;
    int a = (int)(255 * on);
    if (blink)
    {
        UiShadow(x - 2, y - 2, w + 4, h + 4, r + 2, 16, D3DCOLOR_ARGB((int)(200 * on), 104, 232, 240));
        if (fill) UiRoundRect(x, y, w, h, r, D3DCOLOR_ARGB((int)(190 * on), 104, 232, 240), D3DCOLOR_ARGB((int)(190 * on), 28, 196, 214));
    }
    UiRoundRing(x - pad, y - pad, w + pad * 2, h + pad * 2, r + pad, 2.5f, D3DCOLOR_ARGB(a, 170, 156, 255));
}

static void draw_nunchuk(float ox, float oy, float s, int hiItem, int blink)
{
    const D3DCOLOR white = pad_rgb(238, 240, 244), white2 = pad_rgb(204, 208, 216), dark = pad_rgb(64, 66, 76);
    float x, y, w, h, r;
    UiShadow(ox + 3 * s, oy, 24 * s, 70 * s, 12 * s, 18, UI_COL_SHADOW);
    UiRoundRect(ox + 3 * s, oy + 12 * s, 24 * s, 58 * s, 12 * s, white, white2);
    UiRoundRect(ox + 4 * s, oy, 22 * s, 16 * s, 8 * s, white, white2);
    UiCircle(ox + 15 * s, oy + 5 * s, 2.6f * s, pad_rgb(214, 216, 224));
    UiText(UI_BOLD, 3.2f * s, ox + 15 * s, oy + 5 * s, dark, "C", UI_CENTER);
    UiRoundRect(ox + 6 * s, oy + 9 * s, 18 * s, 5 * s, 2 * s, pad_rgb(214, 216, 224), pad_rgb(190, 194, 204));
    UiText(UI_BOLD, 3.2f * s, ox + 15 * s, oy + 11.5f * s, dark, "Z", UI_CENTER);
    UiCircle(ox + 15 * s, oy + 26 * s, 7 * s, dark);
    UiCircle(ox + 15 * s, oy + 26 * s, 4.5f * s, pad_rgb(170, 174, 184));
    if (nunchuk_shape(hiItem, &x, &y, &w, &h, &r))
        draw_outline(ox + x * s, oy + y * s, w * s, h * s, r * s, blink, hiItem != CX_WII_NSHAKE);
}

static int classic_shape(int item, float *x, float *y, float *w, float *h, float *r)
{
    static const float shapes[][6] = {
        { CX_WII_CC_L, 6, 0, 22, 6, 3 }, { CX_WII_CC_R, 72, 0, 22, 6, 3 }, { CX_WII_CC_ZL, 28, 1, 13, 5, 2.5f },
        { CX_WII_CC_ZR, 59, 1, 13, 5, 2.5f }, { CX_WII_CC_UP, 18, 13, 4, 4.5f, 0.8f }, { CX_WII_CC_DOWN, 18, 22.5f, 4, 4.5f, 0.8f },
        { CX_WII_CC_LEFT, 13, 18, 4.5f, 4, 0.8f }, { CX_WII_CC_RIGHT, 22.5f, 18, 4.5f, 4, 0.8f },
        { CX_WII_CC_X, 76.6f, 9.6f, 6.8f, 6.8f, 3.4f }, { CX_WII_CC_A, 83.6f, 16.6f, 6.8f, 6.8f, 3.4f },
        { CX_WII_CC_B, 76.6f, 23.6f, 6.8f, 6.8f, 3.4f }, { CX_WII_CC_Y, 69.6f, 16.6f, 6.8f, 6.8f, 3.4f },
        { CX_WII_CC_MINUS, 40, 16, 4, 4, 2 }, { CX_WII_CC_HOME, 47.6f, 15.6f, 4.8f, 4.8f, 2.4f }, { CX_WII_CC_PLUS, 56, 16, 4, 4, 2 },
    };
    int i;
    for (i = 0; i < (int)(sizeof(shapes) / sizeof(shapes[0])); i++)
        if ((int)shapes[i][0] == item)
        {
            *x = shapes[i][1], *y = shapes[i][2], *w = shapes[i][3], *h = shapes[i][4], *r = shapes[i][5];
            return 1;
        }
    return 0;
}

static void draw_classic(float ox, float oy, float s, int hiItem, int blink)
{
    const D3DCOLOR white = pad_rgb(238, 240, 244), white2 = pad_rgb(204, 208, 216), dark = pad_rgb(64, 66, 76);
    const D3DCOLOR key = pad_rgb(214, 216, 224), grey = pad_rgb(170, 174, 184);
    static const char *const abxy[4] = { "x", "a", "b", "y" };
    static const float pos[4][2] = { { 80, 13 }, { 87, 20 }, { 80, 27 }, { 73, 20 } };
    float x, y, w, h, r;
    int k;
    UiRoundRect(ox + 6 * s, oy, 22 * s, 8 * s, 3 * s, grey, white2);
    UiRoundRect(ox + 72 * s, oy, 22 * s, 8 * s, 3 * s, grey, white2);
    UiRoundRect(ox + 28 * s, oy + 1 * s, 13 * s, 6 * s, 2.5f * s, key, grey);
    UiRoundRect(ox + 59 * s, oy + 1 * s, 13 * s, 6 * s, 2.5f * s, key, grey);
    UiShadow(ox, oy + 5 * s, 100 * s, 40 * s, 14 * s, 18, UI_COL_SHADOW);
    UiRoundRect(ox, oy + 5 * s, 100 * s, 40 * s, 14 * s, white, white2);
    UiText(UI_BOLD, 2.6f * s, ox + 17 * s, oy + 2.6f * s, dark, "L", UI_CENTER);
    UiText(UI_BOLD, 2.6f * s, ox + 83 * s, oy + 2.6f * s, dark, "R", UI_CENTER);
    UiRoundRect(ox + 13 * s, oy + 18 * s, 14 * s, 4 * s, 0.8f * s, dark, dark);
    UiRoundRect(ox + 18 * s, oy + 13 * s, 4 * s, 14 * s, 0.8f * s, dark, dark);
    for (k = 0; k < 4; k++)
    {
        UiCircle(ox + pos[k][0] * s, oy + pos[k][1] * s, 3.4f * s, key);
        UiText(UI_BOLD, 3.4f * s, ox + pos[k][0] * s, oy + pos[k][1] * s, dark, abxy[k], UI_CENTER);
    }
    UiCircle(ox + 42 * s, oy + 18 * s, 2 * s, key);
    UiText(UI_BOLD, 2.6f * s, ox + 42 * s, oy + 18 * s, dark, "-", UI_CENTER);
    UiCircle(ox + 50 * s, oy + 18 * s, 2.4f * s, pad_rgb(90, 160, 230));
    UiCircle(ox + 58 * s, oy + 18 * s, 2 * s, key);
    UiText(UI_BOLD, 2.6f * s, ox + 58 * s, oy + 18 * s, dark, "+", UI_CENTER);
    for (k = 0; k < 2; k++)
    {
        UiCircle(ox + (34 + 32 * k) * s, oy + 33 * s, 5.5f * s, dark);
        UiCircle(ox + (34 + 32 * k) * s, oy + 33 * s, 3.5f * s, grey);
    }
    if (classic_shape(hiItem, &x, &y, &w, &h, &r)) draw_outline(ox + x * s, oy + y * s, w * s, h * s, r * s, blink, 1);
}

static void controls_draw(const UiMenu *m)
{
    static UiAnim selX, selY;
    static int lastCol = -1;
    const CxPadMap *map;
    CxPadMap def;
    int i, col, selItem = ctl_item(m->sel);
    float row, x = CTL_X, y = CTL_Y, sx, sy;
    char buf[320];
    if (s_ctl.c) map = ctl_map(s_ctl.c);
    else
    {
        if (s_ctl.wii) cx_wiimap_default(&def, 1);
        else cx_padmap_default(&def);
        map = &def;
    }

    UiDim();
    UiPanel(x, y, CTL_W, CTL_H, 22);
    UiText(UI_BOLD, 30, x + 40, y + 50, UI_COL_TEXT, Tr(T_CONTROLS), UI_LEFT);
    UiRoundRect(x + 40, y + 74, 30, 4, 2, UI_COL_ACCENT_HI, UI_COL_ACCENT);
    {
        float tx = x + 40 + UiTextWidth(UI_BOLD, 30, Tr(T_CONTROLS)) + 20;
        UiText(UI_REGULAR, 22, tx, y + 50, UI_COL_TEXT2, Tr(s_ctl.wii ? T_WII_REMOTE : T_GC_CONTROLLER), UI_LEFT);
        if (!g_menuWiiGame)
            UiFooter(tx + UiTextWidth(UI_REGULAR, 22, Tr(s_ctl.wii ? T_WII_REMOTE : T_GC_CONTROLLER)) + 16, y + 50, "LT/RT");
    }
    {
        float r = x + CTL_W - 40, w;
        _snprintf(buf, sizeof(buf) - 1, Tr(T_PLAYER), s_ctl.player + 1);
        buf[sizeof(buf) - 1] = 0;
        r -= UiFooterWidth("RB");
        UiFooter(r, y + 50, "RB");
        w = UiTextWidth(UI_BOLD, 22, buf);
        UiText(UI_BOLD, 22, r - 16, y + 50, UI_COL_TEXT, buf, UI_RIGHT);
        r -= 16 + w + 16 + UiFooterWidth("LB");
        UiFooter(r, y + 50, "LB");
        if (s_ctl.player)
        {
            _snprintf(buf, sizeof(buf) - 1, Tr(T_USED_WHEN), s_ctl.player + 1);
            buf[sizeof(buf) - 1] = 0;
            UiText(UI_REGULAR, 16, x + CTL_W - 40, y + 82, UI_COL_TEXT3, buf, UI_RIGHT);
        }
    }

    heading(ctl_col_x(0) + 20, y + CTL_TOP - 22, Tr(T_HEAD_BUTTONS));
    heading(ctl_col_x(1) + 20, y + CTL_TOP - 22, Tr(T_HEAD_DPAD));
    heading(ctl_col_x(2) + 20, y + CTL_TOP - 22, Tr(s_ctl.wii ? T_HEAD_WII : T_HEAD_STICKS));

    ctl_place(selItem, &col, &row);
    sx = anim_step(&selX, ctl_col_x(col), col != lastCol);
    sy = anim_step(&selY, ctl_row_y(row), col != lastCol);
    lastCol = col;
    selection_bar(sx, sy + 3, CTL_COLW, CTL_ROW - 6);

    for (i = 0; i < ctl_count(); i++)
    {
        int item = ctl_item(i), s = i == m->sel;
        float cx, cy;
        ctl_place(item, &col, &row);
        cx = ctl_col_x(col);
        cy = ctl_row_y(row) + CTL_ROW * 0.5f;
        if (ctl_is_button(item))
        {
            UiText(s ? UI_BOLD : UI_REGULAR, 20, cx + 24, cy, s ? UI_COL_TEXT : UI_COL_TEXT2, ctl_button_label(item), UI_LEFT);
            if (s_ctl.capturing && item == s_ctl.capItem)
                UiText(UI_BOLD, 18, cx + CTL_COLW - 18, cy, UI_COL_ACCENT_HI, Tr(T_PRESS_INPUT), UI_RIGHT);
            else
            {
                ctl_hints(map->src[item], buf, sizeof(buf));
                if (!buf[0]) UiText(UI_REGULAR, 18, cx + CTL_COLW - 18, cy, UI_COL_TEXT3, Tr(T_NO_INPUT_SET), UI_RIGHT);
                else
                {
                    float w = UiFooterWidth(buf), maxW = CTL_COLW - 130;
                    if (w <= maxW) UiFooter(cx + CTL_COLW - 18 - w, cy, buf);
                    else
                    {
                        char n[64];
                        int k, cnt = 0;
                        for (k = 0; k < CX_SRC_COUNT; k++) cnt += (map->src[item] >> k) & 1;
                        _snprintf(n, sizeof(n) - 1, Tr(T_N_INPUTS), cnt);
                        n[sizeof(n) - 1] = 0;
                        UiText(UI_REGULAR, 18, cx + CTL_COLW - 18, cy, UI_COL_TEXT2, n, UI_RIGHT);
                    }
                }
            }
        }
        else
        {
            static const int labels[] = { T_MAIN_STICK, T_C_STICK, T_INVERT, T_DEAD_ZONE, T_SENSITIVITY, T_RUMBLE_GC, T_RESET_DEFAULT, T_BACK };
            int label = item == C_ORIENT ? T_ORIENTATION : item == C_EXT ? T_EXTENSION : item == C_POINTER ? T_POINTER
                      : item == C_NSTICK ? T_NUNCHUK_STICK : item == C_PTRMODE ? T_POINTER_MODE : item == C_TILT ? T_TILT
                      : labels[item - C_STICK];
            UiText(s ? UI_BOLD : UI_REGULAR, 20, cx + 24, cy, s ? UI_COL_TEXT : UI_COL_TEXT2, Tr(label), UI_LEFT);
            ctl_value_text(item, map, buf);
            if (buf[0]) draw_value(cx + CTL_COLW - 18, cy, buf, s);
        }
    }

    if (s_ctl.wii)
    {
        int ext = ctl_ext(), hi = s_ctl.capturing ? s_ctl.capItem : selItem;
        int side = ext == CX_WII_EXT_NONE && (!s_ctl.c || s_ctl.c->wiiSideways);
        float top = ctl_row_y(wii_picture_row()) + 8, bottom = y + CTL_H - 86, left = ctl_col_x(2);
        if (ext == CX_WII_EXT_CLASSIC)
        {
            float s = (CTL_COLW - 20) / 100.0f, h;
            if (45 * s > bottom - top) s = (bottom - top) / 45.0f;
            h = 45 * s;
            draw_classic(left + (CTL_COLW - 100 * s) * 0.5f, top + (bottom - top - h) * 0.5f, s, hi, s_ctl.capturing);
        }
        else if (ext == CX_WII_EXT_NUNCHUK)
        {
            float s = (bottom - top) / 104.0f, gap = 30 * s;
            float w = 24 * s + gap + 30 * s, x0 = left + (CTL_COLW - w) * 0.5f;
            draw_wii_remote(x0, top + 2 * s, s, 0, hi, s_ctl.capturing);
            draw_nunchuk(x0 + 24 * s + gap, top + 16 * s, s, hi, s_ctl.capturing);
        }
        else
        {
            float s = side ? (CTL_COLW - 20) / 104.0f : (bottom - top) / 104.0f;
            float w = (side ? 100 : 24) * s, h = (side ? 24 : 100) * s;
            draw_wii_remote(left + (CTL_COLW - w) * 0.5f, top + (bottom - top - h) * 0.5f, s, side, hi, s_ctl.capturing);
        }
    }
    else
    {
        float s = CTL_COLW / 100.0f, top = ctl_row_y(5) + 8, bottom = y + CTL_H - 86;
        draw_gc_pad(ctl_col_x(2), top + (bottom - top - 56 * s) * 0.5f, s, s_ctl.capturing ? s_ctl.capItem : selItem, s_ctl.capturing);
    }

    UiRect(x + 24, y + CTL_H - 78, CTL_W - 48, 1, UI_COL_LINE);
    if (s_ctl.capturing)
    {
        DWORD age = s_ctl.capReleased ? GetTickCount() - s_ctl.capStart : 0;
        float left = age >= CAPTURE_MS ? 0.0f : (CAPTURE_MS - age) / (float)CAPTURE_MS, bw = 220;
        _snprintf(buf, sizeof(buf) - 1, Tr(T_PRESS_FOR), ctl_button_label(s_ctl.capItem));
        buf[sizeof(buf) - 1] = 0;
        UiText(UI_BOLD, 20, x + 40, y + CTL_H - 39, UI_COL_TEXT, buf, UI_LEFT);
        UiFooter(x + CTL_W - 40 - UiFooterWidth(Tr(T_FOOT_CANCEL)), y + CTL_H - 39, Tr(T_FOOT_CANCEL));
        {
            float bx = x + CTL_W - 80 - UiFooterWidth(Tr(T_FOOT_CANCEL)) - bw;
            UiRoundRect(bx, y + CTL_H - 42, bw, 6, 3, D3DCOLOR_ARGB(30, 255, 255, 255), D3DCOLOR_ARGB(30, 255, 255, 255));
            if (left > 0) UiRoundRect(bx, y + CTL_H - 42, bw * left, 6, 3, UI_COL_ACCENT_HI, UI_COL_ACCENT);
        }
    }
    else
    {
        DWORD age = GetTickCount() - s_ctl.msgAt;
        if (ctl_is_button(selItem)) UiFooter(x + 40, y + CTL_H - 39, Tr(T_FOOT_CTL_BUTTON));
        else UiFooter(x + 40, y + CTL_H - 39, Tr(T_FOOT_CTL_OTHER));
        if (s_ctl.msg[0] && age < 3000) UiText(UI_BOLD, 18, x + CTL_W - 40, y + CTL_H - 39, UI_COL_ACCENT_HI, s_ctl.msg, UI_RIGHT);
        else UiText(UI_REGULAR, 16, x + CTL_W - 40, y + CTL_H - 39, UI_COL_TEXT3, Tr(T_BACK_RESERVED), UI_RIGHT);
    }
}

void SettingsBuild(UiMenu *m, const Config *c, int perGame)
{
    s_perGame = perGame;
    s_browser = 0;
    s_ctl.capturing = 0;
    settings_main(m, c);
}

static int graphics_input(UiMenu *m, Config *c, WORD down)
{
    int dir = (down & XINPUT_GAMEPAD_DPAD_RIGHT) ? 1 : (down & XINPUT_GAMEPAD_DPAD_LEFT) ? -1 : 0, id, crt;
    UiMenuNavigate(m, down);
    id = s_gRow[m->sel];
    if ((down & XINPUT_GAMEPAD_B) || (id == G_BACK && (down & XINPUT_GAMEPAD_A)))
    {
        settings_main(m, c);
        m->sel = S_GRAPHICS;
        return SET_NONE;
    }
    if (id == G_RESET && (down & XINPUT_GAMEPAD_A))
    {
        c->zoom = 100;
        c->offsetX = c->offsetY = 0;
        settings_values(m, c);
        return SET_CHANGED;
    }
    if (id == G_RESET || id == G_BACK || !(dir || (down & XINPUT_GAMEPAD_A))) return SET_NONE;
    if (!dir) dir = 1;
    crt = screen_is_crt(c);
    switch (id)
    {
    case G_PRESET:
    {
        int pr = current_preset(c);
        preset_apply(c, pr < 0 ? (dir > 0 ? 0 : 3) : (pr + dir + 4) % 4);
        break;
    }
    case G_FORMAT:
    {
        int f = (c->widescreen ? 1 : c->stretch ? 2 : 0) + dir;
        f = (f + 3) % 3;
        c->widescreen = f == 1;
        c->stretch = f != 0;
        break;
    }
    case G_ZOOM: c->zoom += dir * 2; if (c->zoom < 80) c->zoom = 80; if (c->zoom > 140) c->zoom = 140; break;
    case G_POSX: c->offsetX += dir * 4; if (c->offsetX < -160) c->offsetX = -160; if (c->offsetX > 160) c->offsetX = 160; break;
    case G_POSY: c->offsetY += dir * 4; if (c->offsetY < -120) c->offsetY = -120; if (c->offsetY > 120) c->offsetY = 120; break;
    case G_BRIGHT: c->brightness = (c->brightness + dir + 3) % 3; break;
    case G_VSYNC: c->vsync = ((c->vsync < 0 || c->vsync > 2 ? 1 : c->vsync) + dir + 3) % 3; break;
    case G_FPS30: c->fps30 = !c->fps30; break;
    case G_TEXFILTER: c->texFilter = (c->texFilter + dir + 3) % 3; break;
    case G_SMOOTH: c->filter = !c->filter; break;
    case G_FXAA: c->fxaa = !c->fxaa; break;
    case G_SHARPEN: c->sharpen = (c->sharpen + dir + 3) % 3; if (c->sharpen) c->blur = 0; break;
    case G_BLUR: c->blur = (c->blur + dir + 3) % 3; if (c->blur) c->sharpen = 0; break;
    case G_SCREEN: c->screen = (c->screen + dir + 6) % 6; break;
    }
    ConfigNormalize(c);
    if (screen_is_crt(c) != crt)
        settings_graphics_keep(m, c, id);
    else
        settings_values(m, c);
    return SET_CHANGED;
}

int SettingsInput(UiMenu *m, Config *c, int perGame, WORD down)
{
    int dir, changed = 0;
    s_perGame = perGame;
    if (s_graphicsPage) return graphics_input(m, c, down);
    if (m->page == UI_PAGE_CONTROLS) return controls_input(m, c, down);
    dir = (down & XINPUT_GAMEPAD_DPAD_RIGHT) ? 1 : (down & XINPUT_GAMEPAD_DPAD_LEFT) ? -1 : 0;
    UiMenuNavigate(m, down);
    if (down & XINPUT_GAMEPAD_B) return SET_BACK;
    if (m->sel == S_GRAPHICS && (down & XINPUT_GAMEPAD_A))
    {
        settings_graphics(m, c);
        return SET_NONE;
    }
    if (m->sel == S_CONTROLS && (down & XINPUT_GAMEPAD_A))
    {
        controls_open(m, c);
        return SET_NONE;
    }
    if (m->sel <= S_LOG && (dir || (down & XINPUT_GAMEPAD_A)))
    {
        if (!dir) dir = 1;
        switch (m->sel)
        {
        case S_CPU: c->jit = !c->jit; break;
        case S_CLOCK:
        {
            static const int steps[9] = { 0, 100, 90, 80, 70, 60, 50, 40, 30 };
            int k = 0;
            if (c->cpuClock)
            {
                k = 1;
                while (k < 8 && steps[k] > c->cpuClock) k++;
            }
            if (c->cpuClock == steps[k]) k = (k + dir + 9) % 9;
            c->cpuClock = steps[k];
            break;
        }
        case S_RTSKIP:
        {
            int k = (c->rtSkip < 0 ? 1 : c->rtSkip > 0 ? 2 : 0) + dir;
            k = (k + 3) % 3;
            c->rtSkip = k == 1 ? -1 : k == 2 ? 1 : 0;
            break;
        }
        case S_AUDIO:
            c->audioMs += dir * 50;
            if (c->audioMs < 50) c->audioMs = 50;
            if (c->audioMs > 500) c->audioMs = 500;
            break;
        case S_FPS: c->showFps = ((c->showFps < 0 || c->showFps > 3 ? 0 : c->showFps) + dir + 4) % 4; break;
        case S_DEBUG: c->debugPanel = !c->debugPanel; break;
        case S_LOG:
            c->logMode = ((c->logMode < 0 || c->logMode > 2 ? 0 : c->logMode) + dir + 3) % 3;
            if (s_langPath[0] && !ConfigWriteKey(s_langPath, "log", ConfigLogName(c->logMode))) CX_WARN("[menu] cannot write %s", s_langPath);
            break;
        }
        changed = 1;
    }
    if (m->sel == S_VIEW && (dir || (down & XINPUT_GAMEPAD_A)))
    {
        c->listView = !c->listView;
        if (s_langPath[0] && !ConfigWriteKey(s_langPath, "view", ConfigViewName(c->listView))) CX_WARN("[menu] cannot write %s", s_langPath);
        CX_INFO("[menu] games list view: %s", ConfigViewName(c->listView));
        changed = 1;
    }
    if (m->sel == S_ART_DL && (dir || (down & XINPUT_GAMEPAD_A)))
    {
        c->artDownload = !c->artDownload;
        changed = 1;
    }
    if (m->sel == S_DISC && (dir || (down & XINPUT_GAMEPAD_A)))
    {
        c->discSpeed = !c->discSpeed;
        changed = 1;
    }
    if (m->sel == S_ART_ALL && (down & XINPUT_GAMEPAD_A))
    {
        g_artAllAsked = 1;
        return SET_ART_ALL;
    }
    if (m->sel == S_LANGUAGE && (dir || (down & XINPUT_GAMEPAD_A)))
    {
        if (s_browser && !dir) return SET_LANGUAGE;
        LanguageChange(c, (LangGet() + (dir ? dir : 1) + LANG_COUNT) % LANG_COUNT);
        settings_main(m, c);
        m->sel = S_LANGUAGE;
        return SET_NONE;
    }
    settings_values(m, c);
    if (changed) return SET_CHANGED;
    if (down & XINPUT_GAMEPAD_A)
    {
        if (m->sel == m->count - 1) return SET_BACK;
        if (m->sel == S_SAVE_ALL) return SET_SAVE_ALL;
        if (perGame && m->sel == S_SAVE_ALL + 1) return SET_SAVE_GAME;
    }
    return SET_NONE;
}

int g_settingsTest;
int g_menuWiiGame;
int g_artAllAsked;

void SettingsScreen(IDirect3DDevice9 *dev, Config *c, const char *path)
{
    UiMenu m;
    UiInput in;
    UiInputInit(&in);
    SettingsBuild(&m, c, 0);
    s_browser = 1;
    if (g_settingsTest == 2) settings_graphics(&m, c);
    else if (g_settingsTest == 3) controls_open(&m, c);
    for (;;)
    {
        int r = SettingsInput(&m, c, 0, UiInputPoll(&in));
        if (r == SET_LANGUAGE)
        {
            int lang = LanguageScreen(dev, LangGet(), 0);
            if (lang >= 0) LanguageChange(c, lang);
            settings_main(&m, c);
            m.sel = S_LANGUAGE;
            UiInputInit(&in);
            continue;
        }
        if (r == SET_BACK || r == SET_ART_ALL) break;
        if (r == SET_SAVE_ALL)
        {
            CX_INFO("[menu] settings for all games %s to %s", ConfigWriteMenuKeys(c, path, 1) ? "saved" : "NOT saved", path);
            break;
        }
        dev->Clear(0, NULL, D3DCLEAR_TARGET, UI_COL_BG_BOTTOM, 1.0f, 0);
        UiBegin(dev);
        UiBackdrop();
        UiMenuDraw(&m);
        UiEnd();
        dev->Present(NULL, NULL, NULL, NULL);
        Sleep(16);
    }
    s_browser = 0;
}

#define LANG_CARD_W 220.0f
#define LANG_CARD_H 196.0f
#define LANG_GAP 24.0f

static void lang_card_pos(int i, float *x, float *y)
{
    int row = i < 4 ? 0 : 1, n = row ? LANG_COUNT - 4 : 4, col = row ? i - 4 : i;
    float total = n * LANG_CARD_W + (n - 1) * LANG_GAP;
    *x = (UI_WIDTH - total) * 0.5f + col * (LANG_CARD_W + LANG_GAP);
    *y = row ? 408.0f : 188.0f;
}

static int lang_other_row(int i)
{
    float x, y, bx, by, best = 1e9f;
    int k, pick = i;
    lang_card_pos(i, &x, &y);
    for (k = 0; k < LANG_COUNT; k++)
    {
        float d;
        if ((k < 4) == (i < 4)) continue;
        lang_card_pos(k, &bx, &by);
        d = fabsf(bx - x);
        if (d < best)
        {
            best = d;
            pick = k;
        }
    }
    return pick;
}

int LanguageScreen(IDirect3DDevice9 *dev, int initial, int firstStart)
{
    IDirect3DTexture9 *flags[LANG_COUNT];
    UiInput in;
    UiAnim ax, ay;
    int sel = initial >= 0 && initial < LANG_COUNT ? initial : LANG_EN, i, result = -2;
    memset(&ax, 0, sizeof(ax));
    memset(&ay, 0, sizeof(ay));
    for (i = 0; i < LANG_COUNT; i++)
    {
        int w = 0, h = 0;
        u8 *px = cx_png_decode(s_flagPng[i], s_flagPngSize[i], &w, &h, FLAG_W * FLAG_H);
        flags[i] = px ? UiImageCreate(dev, px, w, h) : NULL;
        free(px);
    }
    UiInputInit(&in);
    CX_INFO("[lang] language list (%s)", firstStart ? "first start" : "settings");
    while (result == -2)
    {
        WORD down = UiInputPoll(&in);
        float cx, cy, now = UiTime();
        if (down & XINPUT_GAMEPAD_DPAD_LEFT) sel = (sel + LANG_COUNT - 1) % LANG_COUNT;
        if (down & XINPUT_GAMEPAD_DPAD_RIGHT) sel = (sel + 1) % LANG_COUNT;
        if (down & (XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN)) sel = lang_other_row(sel);
        if (down & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_START)) result = sel;
        else if (!firstStart && (down & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_BACK))) result = -1;

        dev->Clear(0, NULL, D3DCLEAR_TARGET, UI_COL_BG_BOTTOM, 1.0f, 0);
        UiBegin(dev);
        UiBackdrop();
        UiBrand(UI_SAFE_X, 72, 34);
        UiText(UI_BOLD, 34, UI_WIDTH * 0.5f, 134, UI_COL_TEXT, TrIn(sel, T_LANG_TITLE), UI_CENTER);
        lang_card_pos(sel, &cx, &cy);
        cx = anim_step(&ax, cx, 0);
        cy = anim_step(&ay, cy, 0);
        UiShadow(cx - 4, cy - 4, LANG_CARD_W + 8, LANG_CARD_H + 8, 24, 26, D3DCOLOR_ARGB(150, 28, 196, 214));
        for (i = 0; i < LANG_COUNT; i++)
        {
            float x, y;
            int s = i == sel;
            lang_card_pos(i, &x, &y);
            UiShadow(x, y + 8, LANG_CARD_W, LANG_CARD_H, 20, 24, UI_COL_SHADOW);
            UiRoundRect(x, y, LANG_CARD_W, LANG_CARD_H, 20, s ? D3DCOLOR_ARGB(255, 44, 42, 64) : UI_COL_PANEL_TOP,
                        s ? D3DCOLOR_ARGB(255, 34, 32, 50) : UI_COL_PANEL);
            UiRoundRing(x, y, LANG_CARD_W, LANG_CARD_H, 20, 1.0f, UI_COL_LINE);
            if (flags[i])
            {
                const float fw = 176, fh = 117, fx = x + (LANG_CARD_W - fw) * 0.5f, fy = y + 20;
                UiShadow(fx, fy + 4, fw, fh, 8, 12, D3DCOLOR_ARGB(140, 0, 0, 0));
                UiImage(flags[i], fx, fy, fw, fh, 8, s ? D3DCOLOR_ARGB(255, 255, 255, 255) : D3DCOLOR_ARGB(255, 200, 200, 200));
                UiRoundRing(fx, fy, fw, fh, 8, 1.0f, D3DCOLOR_ARGB(50, 255, 255, 255));
            }
            UiText(s ? UI_BOLD : UI_REGULAR, 22, x + LANG_CARD_W * 0.5f, y + 166, s ? UI_COL_TEXT : UI_COL_TEXT2, TrIn(i, T_LANG_NAME),
                   UI_CENTER);
        }
        {
            float on = 0.75f + 0.25f * sinf(now * 4.0f);
            UiRoundRing(cx - 3, cy - 3, LANG_CARD_W + 6, LANG_CARD_H + 6, 23, 3.0f, D3DCOLOR_ARGB((int)(255 * on), 104, 232, 240));
        }
        UiScreenFooter(TrIn(sel, firstStart ? T_FOOT_LANG_FIRST : T_FOOT_LANG));
        UiEnd();
        dev->Present(NULL, NULL, NULL, NULL);
        Sleep(16);
    }
    for (i = 0; i < LANG_COUNT; i++)
        if (flags[i]) UiImageRelease(dev, flags[i]);
    CX_INFO("[lang] language list: %s", result >= 0 ? LangCode(result) : "left");
    return result;
}

void AboutDraw(void)
{
    const float x = 150, y = 46, w = 980, h = 628, cx = x + 52, col2 = x + 560;
    float ty;
    UiDim();
    UiPanel(x, y, w, h, 24);
    UiBrand(cx, y + 72, 44);
    UiText(UI_REGULAR, 18, x + w - 52, y + 62, UI_COL_TEXT2, "Version " CX_VERSION_STRING, UI_RIGHT);
    UiText(UI_REGULAR, 16, x + w - 52, y + 88, UI_COL_TEXT3, "Built " __DATE__, UI_RIGHT);
    UiText(UI_REGULAR, 24, cx, y + 146, UI_COL_TEXT, "A Nintendo GameCube and Wii emulator for the Xbox 360", UI_LEFT);
    {
        float a = UiText(UI_REGULAR, 20, cx, y + 184, UI_COL_TEXT2, "Original project by ", UI_LEFT);
        UiText(UI_BOLD, 20, cx + a, y + 184, UI_COL_TEXT, "Mohamed Aymen (kernel64)", UI_LEFT);
    }
    UiText(UI_REGULAR, 17, cx, y + 214, UI_COL_ACCENT_HI, "KixCube360 fork maintained by Khalil Xmodz", UI_LEFT);
    UiRect(x + 32, y + 246, w - 64, 1, UI_COL_LINE);

    ty = y + 280;
    heading(cx, ty, "ENGINE");
    paragraph(UI_REGULAR, 19, cx, ty + 16, 460, 6, UI_COL_TEXT2,
              "Gekko and Broadway recompiled to PowerPC.\nFlipper and Hollywood graphics on the Xenos GPU.\n"
              "DSP sound: AX and Zelda microcodes, high level.\nWii: IOS, Wii Remote and its extensions emulated.");
    heading(col2, ty, "ACKNOWLEDGEMENTS");
    ty += 16 + paragraph(UI_REGULAR, 19, col2, ty + 16, 368, 6, UI_COL_TEXT2,
                         "Thanks to the Dolphin project, whose documentation and code guided this work, "
                         "and to the zlib, Zstandard and BearSSL projects.");
    UiText(UI_REGULAR, 17, col2, ty + 18, UI_COL_TEXT3, "Details and licences: THIRD_PARTY_NOTICES.txt", UI_LEFT);

    ty = y + 462;
    heading(cx, ty, "LICENCE");
    paragraph(UI_REGULAR, 17, cx, ty + 14, w - 104, 4, UI_COL_TEXT3,
              "Free software under the GNU GPL v2. Interface fonts: Inter and Noto Sans Arabic (SIL Open Font License).\n"
              "GameCube and Wii are trademarks of Nintendo; this project is not affiliated with Nintendo. "
              "Play only games dumped from discs you own.");
    UiRect(x + 32, y + h - 72, w - 64, 1, UI_COL_LINE);
    UiFooter(cx, y + h - 36, "B:Back");
}

void AboutScreen(IDirect3DDevice9 *dev)
{
    UiInput in;
    UiInputInit(&in);
    for (;;)
    {
        WORD down = UiInputPoll(&in);
        if (down & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_X | XINPUT_GAMEPAD_BACK)) return;
        dev->Clear(0, NULL, D3DCLEAR_TARGET, UI_COL_BG_BOTTOM, 1.0f, 0);
        UiBegin(dev);
        UiBackdrop();
        AboutDraw();
        UiEnd();
        dev->Present(NULL, NULL, NULL, NULL);
        Sleep(16);
    }
}

int ConfirmQuit(IDirect3DDevice9 *dev)
{
    UiInput in;
    UiInputInit(&in);
    for (;;)
    {
        WORD down = UiInputPoll(&in);
        const float w = 640, h = 220, x = (UI_WIDTH - w) / 2, y = (UI_HEIGHT - h) / 2;
        if (down & XINPUT_GAMEPAD_A) return 1;
        if (down & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_BACK)) return 0;
        dev->Clear(0, NULL, D3DCLEAR_TARGET, UI_COL_BG_BOTTOM, 1.0f, 0);
        UiBegin(dev);
        UiBackdrop();
        UiPanel(x, y, w, h, 22);
        if (LangRtl())
        {
            UiText(UI_BOLD, 30, x + w - 48, y + 70, UI_COL_TEXT, Tr(T_QUIT_ASK), UI_RIGHT);
            UiFooter(x + w - 48 - UiFooterWidth(Tr(T_FOOT_QUIT)), y + h - 50, Tr(T_FOOT_QUIT));
        }
        else
        {
            UiText(UI_BOLD, 30, x + 48, y + 70, UI_COL_TEXT, Tr(T_QUIT_ASK), UI_LEFT);
            UiFooter(x + 48, y + h - 50, Tr(T_FOOT_QUIT));
        }
        UiEnd();
        dev->Present(NULL, NULL, NULL, NULL);
        Sleep(16);
    }
}
