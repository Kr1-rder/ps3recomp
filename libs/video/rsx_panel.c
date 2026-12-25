/* The frame rate panel (rsx_panel.h): the look of a Greek black vase, as the launcher's bands. Black glaze with a clay
 * line and a key pattern, ash lettering, and the loads as strokes of red paint. Laid out for 720 lines and scaled. */
#ifdef _WIN32
#include "rsx_panel.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PN_GLAZE 0x14100Eu
#define PN_CLAY  0xC0673Cu   /* the lines, the key pattern, the small words */
#define PN_ASH   0xF1E9DBu   /* the figures, a good frame */
#define PN_ASH2  0xCDC2B1u   /* the labels */
#define PN_PAINT 0xB3231Au   /* the strokes */
#define PN_SLOW  0xF0A03Cu   /* a slow frame, or 20-28 frames a second */
#define PN_HITCH 0xFF4A36u   /* a hitch, or under 20 frames a second */

#define PN_TEXT_W 1088       /* the largest text it draws at once */
#define PN_TEXT_H 128

/* The fonts at one scale and the image GDI draws them into: the panel and the menu are painted by different threads, so
 * each has its own. */
enum { F_BIG, F_MID, F_ROW, F_SMALL, F_BOLD, F_HEAD, F_COUNT };
typedef struct {
    HDC dc;
    uint32_t* bits;
    HFONT font[F_COUNT];
    float at;
} Type;

typedef struct { uint32_t* px; int stride, w, h; Type* ty; } Canvas;

static const wchar_t* s_family = L"Segoe UI";
static const wchar_t* s_head;   /* the menu's and the questions' headings, NULL: s_family */
void rsx_panel_font(const wchar_t* family) { if (family && *family) s_family = family; }

/* rgb over one pixel at coverage t. */
static void dot(const Canvas* c, int x, int y, uint32_t rgb, float t)
{
    if (x < 0 || y < 0 || x >= c->w || y >= c->h || t <= 0.0f) return;
    if (t > 1.0f) t = 1.0f;
    uint32_t* const q = c->px + (size_t)y * c->stride + x;
    const uint32_t src = ((rgb >> 16) & 0xFF) | (rgb & 0xFF00u) | ((rgb & 0xFF) << 16) | 0xFF000000u, dst = *q;
    uint32_t o = 0;
    for (int s = 0; s < 32; s += 8)
        o |= (uint32_t)((float)((src >> s) & 0xFF) * t + (float)((dst >> s) & 0xFF) * (1.0f - t) + 0.5f) << s;
    *q = o;
}

static void fill(const Canvas* c, int x0, int y0, int x1, int y1, uint32_t rgb, float t)
{
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) dot(c, x, y, rgb, t);
}

static int px(float v, float k) { return (int)lroundf(v * k); }
static int px1(float v, float k) { const int r = px(v, k); return r < 1 ? 1 : r; }

/* A repeatable 0..1 for a pair of numbers. */
static float noise(int a, int b)
{
    uint32_t h = (uint32_t)a * 374761393u + (uint32_t)b * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return (float)((h ^ (h >> 16)) & 0xFFFF) / 65535.0f;
}

/* --- text: GDI draws it white on black, and its coverage is put on in the colour --- */

static int text_ready(Type* t, float k)
{
    static const float size[F_COUNT] = { 29.0f, 17.0f, 14.5f, 12.0f, 14.5f, 20.0f };
    static const int weight[F_COUNT] = { FW_BOLD, FW_BOLD, FW_NORMAL, FW_NORMAL, FW_BOLD, FW_BOLD };
    if (!t->dc) {
        BITMAPINFO bi;
        memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = PN_TEXT_W;
        bi.bmiHeader.biHeight = -PN_TEXT_H;   /* top-down */
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        HDC dc = CreateCompatibleDC(NULL);
        HBITMAP bmp = dc ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void**)&t->bits, NULL, 0) : NULL;
        if (!bmp || !t->bits) {
            if (dc) DeleteDC(dc);
            return 0;
        }
        SelectObject(dc, bmp);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        SetTextAlign(dc, TA_LEFT | TA_BASELINE);
        t->dc = dc;
    }
    if (t->at != k) {
        for (int i = 0; i < F_COUNT; i++) {
            HFONT f = CreateFontW(-px1(size[i], k), 0, 0, 0, weight[i], FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS,
                                  i == F_HEAD && s_head ? s_head : s_family);
            if (!f) return 0;
            SelectObject(t->dc, f);   /* off the old one, so that it can go */
            if (t->font[i]) DeleteObject(t->font[i]);
            t->font[i] = f;
        }
        t->at = k;
    }
    return 1;
}

/* s, UTF-8, as Windows wants it; how many characters. */
static int widen(const char* s, wchar_t w[256])
{
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, w, 256);
    if (n < 1) w[0] = 0;
    return n < 1 ? 0 : n - 1;
}

static int text_width(const Canvas* c, int font, const char* s)
{
    wchar_t ws[256];
    SIZE sz = { 0, 0 };
    SelectObject(c->ty->dc, c->ty->font[font]);
    GetTextExtentPoint32W(c->ty->dc, ws, widen(s, ws), &sz);
    return sz.cx;
}

/* s on the baseline y, from x; its width comes back. */
static int text(const Canvas* c, int font, int x, int y, const char* s, uint32_t rgb)
{
    const HDC dc = c->ty->dc;
    const int w = text_width(c, font, s), base = PN_TEXT_H * 3 / 4, edge = 4;
    const int tw = w + 2 * edge < PN_TEXT_W ? w + 2 * edge : PN_TEXT_W;
    wchar_t ws[256];
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    const int top = base > tm.tmAscent ? base - tm.tmAscent : 0;
    const int end = base + tm.tmDescent < PN_TEXT_H ? base + tm.tmDescent : PN_TEXT_H;
    RECT r = { 0, top, tw, end };
    FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
    TextOutW(dc, edge, base, ws, widen(s, ws));
    GdiFlush();
    for (int j = top; j < end; j++)
        for (int i = 0; i < tw; i++) {
            const uint32_t cov = (c->ty->bits[(size_t)j * PN_TEXT_W + i] >> 8) & 0xFF;
            if (cov) dot(c, x + i - edge, y + j - base, rgb, (float)cov / 255.0f);
        }
    return w;
}

static void text_right(const Canvas* c, int font, int x1, int y, const char* s, uint32_t rgb)
{
    text(c, font, x1 - text_width(c, font, s), y, s, rgb);
}

/* --- the ornaments --- */

/* A key pattern: hooks standing on a line, each cell u x u, from x0 to about x1. */
static void key_pattern(const Canvas* c, int x0, int x1, int y, int u, float t)
{
    static const char* const row[5] = { "#####.", "#...#.", "#.###.", "#.....", "######" };
    const int n = (x1 - x0) / (6 * u), left = x0 + (x1 - x0 - n * 6 * u) / 2;
    for (int i = 0; i < n * 6; i++)
        for (int r = 0; r < 5; r++)
            if (row[r][i % 6] == '#')
                fill(c, left + i * u, y + r * u, left + (i + 1) * u, y + (r + 1) * u, PN_CLAY, t);
}

/* A stroke of paint from x0, len long: every bristle ends in its own place and runs dry towards the end. seed: which
 * stroke, so that no two are alike and each is the same from one painting to the next. */
static void stroke(const Canvas* c, int x0, int y0, int len, int h, float k, int seed)
{
    if (len <= 0) return;
    const float dry = 26.0f * k;
    const int grain = px1(3.0f, k);
    for (int j = 0; j < h; j++) {
        const int b = (int)((float)j / k * 1.5f) + seed * 64;      /* the bristle */
        const float edge = (j == 0 || j == h - 1) ? 0.55f : 1.0f;
        const float end = (float)len - noise(b, 1) * (dry < (float)len * 0.6f ? dry : (float)len * 0.6f) * 0.6f;
        const int start = (int)(noise(b, 2) * 2.5f * k);
        const float shade = 0.82f + 0.36f * noise(b, 3);
        uint32_t rgb = 0;
        for (int s = 0; s < 24; s += 8) {
            const float v = (float)((PN_PAINT >> s) & 0xFF) * shade;
            rgb |= (uint32_t)(v > 255.0f ? 255.0f : v) << s;
        }
        for (int i = start; (float)i < end; i++) {
            const float left = (end - (float)i) / dry;
            float t = edge;
            if (left < 1.0f && noise(b, 100 + i / grain) > 0.35f + left) t *= 0.35f;
            dot(c, x0 + i, y0 + j, rgb, t);
        }
    }
}

/* The last frames' times as bars on the line y1, two frames a bar and the slower of each pair, the newest on the right,
 * against the median of them all: 1.25 times it slow, 1.8 times a hitch. */
static void graph(const Canvas* c, const RsxPanel* p, int x0, int x1, int y1, int high, float k)
{
    float v[128], sorted[256];
    const int nb = p->n / 2, gap = px1(0.67f, k);
    int ns = 0;
    if (!p->ft || nb < 1 || p->n > 256) return;
    for (int j = 0; j < nb; j++) {
        const int i0 = ((p->at - 2 * (nb - j)) % p->n + p->n) % p->n;
        const float a = p->ft[i0], b = p->ft[(i0 + 1) % p->n];
        v[j] = a > b ? a : b;
        if (a > 0.0f) sorted[ns++] = a;
        if (b > 0.0f) sorted[ns++] = b;
    }
    if (!ns) return;
    for (int i = 1; i < ns; i++) {
        const float t = sorted[i];
        int j = i - 1;
        while (j >= 0 && sorted[j] > t) { sorted[j + 1] = sorted[j]; j--; }
        sorted[j + 1] = t;
    }
    const float med = sorted[ns / 2];
    for (int j = 0; j < nb; j++) {
        if (v[j] <= 0.0f) continue;
        const float m = v[j] / med;
        int h = (int)lroundf((m < 2.6f ? m / 2.6f : 1.0f) * (float)high);
        if (h < px1(3.0f, k)) h = px1(3.0f, k);
        const int x = x0 + (x1 - x0) * j / nb, xn = x0 + (x1 - x0) * (j + 1) / nb;
        fill(c, x, y1 - h, xn - gap > x ? xn - gap : x + 1, y1, m <= 1.25f ? PN_ASH2 : m <= 1.8f ? PN_SLOW : PN_HITCH,
             m <= 1.25f ? 0.8f : 1.0f);
    }
}

/* Black glaze over the whole canvas, t of the picture behind it kept out, and a clay line inside its edge. */
static void vase(const Canvas* c, float t, float k)
{
    const int line = px1(1.0f, k), in = px1(3.0f, k), w = c->w, h = c->h;
    uint32_t glaze = 0;
    const Canvas one = { &glaze, 1, 1, 1, NULL };
    dot(&one, 0, 0, PN_GLAZE, t);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) c->px[(size_t)y * c->stride + x] = glaze;
    fill(c, in, in, w - in, in + line, PN_CLAY, 0.9f);
    fill(c, in, h - in - line, w - in, h - in, PN_CLAY, 0.9f);
    fill(c, in, in + line, in + line, h - in - line, PN_CLAY, 0.9f);
    fill(c, w - in - line, in + line, w - in, h - in - line, PN_CLAY, 0.9f);
}

/* --- the panel --- */

void rsx_panel_paint(const RsxPanel* p, float k, uint32_t* rgba, int stride, int maxw, int maxh, int* pw, int* ph)
{
    static const char* const label[RSX_PANEL_LOADS] = { "CPU", "GPU", "PPU", "SPU", "RSX" };
    *pw = *ph = 0;
    static Type ty;
    if (!text_ready(&ty, k)) return;
    char fps[16] = "--", ms[24] = "-- ms", val[16];
    if (p->fps > 0.0) {
        snprintf(fps, sizeof fps, "%.0f", p->fps < 999.0 ? p->fps : 999.0);
        snprintf(ms, sizeof ms, "%.1f ms", p->ms < 999.9 ? p->ms : 999.9);
    }
    const uint32_t fc = p->fps <= 0.0 ? PN_ASH2 : p->fps >= 28.5 ? PN_ASH : p->fps >= 19.5 ? PN_SLOW : PN_HITCH;
    const int line = px1(1.0f, k), in = px1(3.0f, k), pad = px(13.0f, k);
    const int row_h = px(18.0f, k), y_fps = px(43.0f, k), y_row = px(66.0f, k), high = px(28.0f, k);
    const int y_floor = y_row + (RSX_PANEL_LOADS - 1) * row_h + px(14.0f, k) + high, y_foot = y_floor + px(15.0f, k);
    int w = p->compact ? px(138.0f, k) : px(RSX_PANEL_W, k), h = p->compact ? px(32.0f, k) : y_foot + px(11.0f, k);
    if (w > maxw) w = maxw;
    if (h > maxh) h = maxh;
    const Canvas c = { rgba, stride, w, h, &ty };

    vase(&c, 0.88f, k);
    *pw = w;
    *ph = h;

    if (p->compact) {
        const int y = px(21.5f, k), x = px(12.0f, k);
        const int n = text(&c, F_MID, x, y, fps, fc);
        text(&c, F_SMALL, x + n + px(5.0f, k), y, "FPS", PN_CLAY);
        text_right(&c, F_ROW, w - x, y, ms, PN_ASH2);
        return;
    }

    const int x0 = pad, x1 = w - pad;
    key_pattern(&c, in + 2 * line, w - in - 2 * line, in + 3 * line, line, 0.75f);
    const int n = text(&c, F_BIG, x0, y_fps, fps, fc);
    text(&c, F_ROW, x0 + n + px(6.0f, k), y_fps, "FPS", PN_CLAY);
    text_right(&c, F_MID, x1, y_fps, ms, PN_ASH);

    const int bx0 = x0 + px(36.0f, k), bx1 = x1 - px(40.0f, k), bh = px1(9.0f, k);
    for (int i = 0; i < RSX_PANEL_LOADS; i++) {
        const int y = y_row + i * row_h, load = p->load[i] < 0 ? 0 : p->load[i] > 100 ? 100 : p->load[i];
        const int mid = y - px(4.5f, k);
        text(&c, F_ROW, x0, y, label[i], PN_ASH2);
        fill(&c, bx0, mid, bx1, mid + line, PN_CLAY, 0.35f);
        stroke(&c, bx0, mid - bh / 2, (bx1 - bx0) * load / 100, bh, k, i + 1);
        snprintf(val, sizeof val, "%d%%", load);
        text_right(&c, F_ROW, x1, y, val, PN_ASH);
    }

    graph(&c, p, x0, x1, y_floor, high, k);
    fill(&c, x0, y_floor, x1, y_floor + line, PN_CLAY, 0.8f);
    text(&c, F_SMALL, x0, y_foot, "Frame time", PN_ASH2);
    if (p->key && *p->key) {
        char hint[40];
        snprintf(hint, sizeof hint, "%s: fold", p->key);
        text_right(&c, F_SMALL, x1, y_foot, hint, PN_CLAY);
    }
}

/* --- the settings menu and the system's questions: the same vase, larger --- */

static const char* s_name = "Settings";
static Type s_look_ty;   /* the presenting thread's */

/* An arrow head, its point at x, dir its way, 2 x half high. */
static void chevron(const Canvas* c, int x, int y, int half, int thick, int dir)
{
    for (int j = -half; j <= half; j++)
        fill(c, dir < 0 ? x + abs(j) : x - abs(j) - thick, y + j, dir < 0 ? x + abs(j) + thick : x - abs(j), y + j + 1,
             PN_ASH, 1.0f);
}

/* s cut to fit w, with an ellipsis, into out. */
static const char* fit(const Canvas* c, int font, const char* s, int w, char* out, size_t n)
{
    snprintf(out, n, "%s", s);
    for (size_t len = strlen(out); len && text_width(c, font, out) > w; ) {
        while (len && ((unsigned char)out[--len] & 0xC0) == 0x80) { }
        snprintf(out + len, n - len, "%s", "...");
    }
    return out;
}

static int look_menu(const PS3MenuView* m, unsigned win_h, uint32_t* rgba, int stride, int maxw, int maxh, int* pw, int* ph)
{
    static int first;   /* the first row shown */
    float k = (float)win_h / 720.0f;
    if (k > (float)maxw / 424.0f) k = (float)maxw / 424.0f;
    if (k < 0.6f) k = 0.6f;
    if (!text_ready(&s_look_ty, k)) return 0;
    const int line = px1(1.0f, k), in = px1(3.0f, k), row_h = px(18.0f, k), w = px(424.0f, k);
    const int y_list = px(56.0f, k), foot = px(43.0f, k);
    int room = (int)((float)win_h * 0.92f);
    if (room > maxh) room = maxh;
    int vis = (room - y_list - foot) / row_h;
    if (vis < 3 || w > maxw) return 0;
    if (vis > m->nrows) vis = m->nrows;
    first = ps3_menu_first_row(m->nrows, m->cursor, vis, first);
    const int y_end = y_list + vis * row_h, h = y_end + foot;
    const Canvas c = { rgba, stride, w, h, &s_look_ty };
    const int more = m->nrows > vis, x0 = px(10.0f, k), x1 = w - x0 - (more ? px(8.0f, k) : 0);
    const int tx0 = x0 + px(8.0f, k), tx1 = x1 - px(4.0f, k);
    char s[96], t[96];

    vase(&c, 0.92f, k);
    key_pattern(&c, in + 2 * line, w - in - 2 * line, in + 2 * line, line, 0.75f);
    text(&c, F_HEAD, x0, px(33.0f, k), s_name, PN_ASH);
    fill(&c, x0, px(48.0f, k), w - x0, px(48.0f, k) + line, PN_CLAY, 0.5f);
    for (int i = 0; i < vis; i++) {
        const PS3MenuRow* r = &m->row[first + i];
        const int y = y_list + i * row_h, base = y + px(13.0f, k), mid = y + px(8.5f, k);
        if (r->heading) {
            const int n = text(&c, F_BOLD, x0, base, r->label, PN_CLAY);
            fill(&c, x0 + n + px(8.0f, k), mid, x1, mid + line, PN_CLAY, 0.5f);
            continue;
        }
        const int on = first + i == m->cursor;
        if (on) stroke(&c, x0 - px(4.0f, k), mid - px(8.0f, k), x1 - x0 + px(6.0f, k), px(16.0f, k), k, 7);
        const int font = on ? F_BOLD : F_ROW, side = on ? px(10.0f, k) : 0;
        const int left = tx0 + text(&c, font, tx0, base, fit(&c, font, r->label, (tx1 - tx0) * 6 / 10, s, sizeof s),
                                    on ? PN_ASH : PN_ASH2) + px(12.0f, k);
        const char* v = !strcmp(r->value, "on") ? "On" : !strcmp(r->value, "off") ? "Off" : r->value;
        snprintf(t, sizeof t, "%s%s", v, r->live ? "" : "  (next start)");
        fit(&c, font, t, tx1 - side - left - side, s, sizeof s);
        const int vx = tx1 - side - text_width(&c, font, s);
        text(&c, font, vx, base, s, on || r->live ? PN_ASH : PN_ASH2);
        if (on) {
            chevron(&c, vx - px(8.0f, k), mid, px(4.0f, k), px1(1.3f, k), -1);
            chevron(&c, tx1, mid, px(4.0f, k), px1(1.3f, k), 1);
        }
    }
    if (more) {   /* where in the list these rows are */
        const int bx = w - x0 - px1(2.0f, k), len = y_end - y_list;
        fill(&c, bx, y_list, bx + px1(2.0f, k), y_end, PN_CLAY, 0.25f);
        fill(&c, bx, y_list + len * first / m->nrows, bx + px1(2.0f, k), y_list + len * (first + vis) / m->nrows, PN_CLAY, 1.0f);
    }
    fill(&c, x0, y_end + px(5.0f, k), w - x0, y_end + px(5.0f, k) + line, PN_CLAY, 0.8f);
    text(&c, F_SMALL, x0, y_end + px(19.0f, k), m->note, PN_ASH2);
    text(&c, F_SMALL, x0, y_end + px(33.0f, k), m->hint, PN_CLAY);
    *pw = w;
    *ph = h;
    return 1;
}

/* The question's picture, straight alpha, at x, y, as large as w x h. */
static void picture(const Canvas* c, const PS3SysDialog* d, int x, int y, int w, int h)
{
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            const unsigned char* p = d->icon + ((size_t)(j * d->ih / h) * (size_t)d->iw + (size_t)(i * d->iw / w)) * 4;
            dot(c, x + i, y + j, (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2], (float)p[3] / 255.0f);
        }
}

static int look_question(const PS3SysDialog* d, unsigned win_h, uint32_t* rgba, int stride, int maxw, int maxh, int* pw, int* ph)
{
    float k = (float)win_h / 720.0f;
    if (k > (float)maxw / 424.0f) k = (float)maxw / 424.0f;
    if (k < 0.6f) k = 0.6f;
    if (!text_ready(&s_look_ty, k)) return 0;
    const int line = px1(1.0f, k), in = px1(3.0f, k), w = px(424.0f, k), x0 = px(18.0f, k), row_h = px(19.0f, k);
    const int iw = d->iw > 0 && d->ih > 0 ? px(160.0f, k) : 0, ih = iw ? iw * d->ih / d->iw : 0;
    const int y_icon = px(58.0f, k), y_text = y_icon + (iw ? ih + px(10.0f, k) : 0);
    const int y_btn = y_text + d->nlines * row_h + px(14.0f, k), h = y_btn + px(50.0f, k);
    if (w > maxw || h > maxh) return 0;
    const Canvas c = { rgba, stride, w, h, &s_look_ty };
    char s[200];
    vase(&c, 0.92f, k);
    key_pattern(&c, in + 2 * line, w - in - 2 * line, in + 2 * line, line, 0.75f);
    text(&c, F_HEAD, x0, px(35.0f, k), fit(&c, F_HEAD, d->title, w - 2 * x0, s, sizeof s), PN_ASH);
    fill(&c, x0, px(48.0f, k), w - x0, px(48.0f, k) + line, PN_CLAY, 0.5f);
    if (iw) picture(&c, d, (w - iw) / 2, y_icon, iw, ih);
    for (int i = 0; i < d->nlines && i < PS3_SYSDLG_LINES; i++) {
        const int last = i == d->nlines - 1, font = last ? F_BOLD : F_ROW;
        text(&c, font, x0, y_text + i * row_h + px(13.0f, k), fit(&c, font, d->line[i], w - 2 * x0, s, sizeof s),
             last ? PN_ASH : PN_ASH2);
    }
    const int bw = px(120.0f, k), bh = px(22.0f, k), gap = px(16.0f, k);
    for (int i = 0; i < 2; i++) {
        const int x = (w - 2 * bw - gap) / 2 + i * (bw + gap), on = d->focus == i, font = on ? F_BOLD : F_ROW;
        if (on) stroke(&c, x, y_btn, bw, bh, k, 9 + i);
        fill(&c, x, y_btn + bh, x + bw, y_btn + bh + line, PN_CLAY, on ? 1.0f : 0.5f);
        text(&c, font, x + (bw - text_width(&c, font, d->choice[i])) / 2, y_btn + px(16.0f, k), d->choice[i],
             on ? PN_ASH : PN_ASH2);
    }
    text(&c, F_SMALL, x0, h - px(9.0f, k), d->enter_circle ? "Enter or Circle: choose     Esc or Cross: back"
                                                         : "Enter or Cross: choose     Esc or Circle: back", PN_CLAY);
    *pw = w;
    *ph = h;
    return 1;
}

const RsxLook* rsx_panel_look(const char* name, const wchar_t* head)
{
    static const RsxLook look = { look_question, look_menu };
    if (name && *name) s_name = name;
    if (head && *head) s_head = head;
    return &look;
}
#endif
