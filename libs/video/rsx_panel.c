/* The frame rate panel (rsx_panel.h): the look of a Greek black vase, as the launcher's bands. Black glaze with a clay
 * line and a key pattern, ash lettering, and the loads as strokes of red paint. Laid out for 720 lines and scaled. */
#ifdef _WIN32
#include "rsx_panel.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define PN_GLAZE 0x14100Eu
#define PN_CLAY  0xC0673Cu   /* the lines, the key pattern, the small words */
#define PN_ASH   0xF1E9DBu   /* the figures, a good frame */
#define PN_ASH2  0xCDC2B1u   /* the labels */
#define PN_PAINT 0xB3231Au   /* the strokes */
#define PN_SLOW  0xF0A03Cu   /* a slow frame, or 20-28 frames a second */
#define PN_HITCH 0xFF4A36u   /* a hitch, or under 20 frames a second */

#define PN_TEXT_W 640        /* the largest text it draws at once */
#define PN_TEXT_H 128

typedef struct { uint32_t* px; int stride, w, h; } Canvas;

static const wchar_t* s_family = L"Segoe UI";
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

enum { F_BIG, F_MID, F_ROW, F_SMALL, F_COUNT };
static HDC s_dc;
static uint32_t* s_bits;
static HFONT s_font[F_COUNT];

static int text_ready(float k)
{
    static const float size[F_COUNT] = { 29.0f, 17.0f, 14.5f, 12.0f };
    static float at;
    if (!s_dc) {
        BITMAPINFO bi;
        memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = PN_TEXT_W;
        bi.bmiHeader.biHeight = -PN_TEXT_H;   /* top-down */
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        HDC dc = CreateCompatibleDC(NULL);
        HBITMAP bmp = dc ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void**)&s_bits, NULL, 0) : NULL;
        if (!bmp || !s_bits) {
            if (dc) DeleteDC(dc);
            return 0;
        }
        SelectObject(dc, bmp);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        SetTextAlign(dc, TA_LEFT | TA_BASELINE);
        s_dc = dc;
    }
    if (at != k) {
        for (int i = 0; i < F_COUNT; i++) {
            HFONT f = CreateFontW(-px1(size[i], k), 0, 0, 0, i <= F_MID ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                                  DEFAULT_PITCH | FF_SWISS, s_family);
            if (!f) return 0;
            SelectObject(s_dc, f);   /* off the old one, so that it can go */
            if (s_font[i]) DeleteObject(s_font[i]);
            s_font[i] = f;
        }
        at = k;
    }
    return 1;
}

static int text_width(int font, const char* s)
{
    SIZE sz = { 0, 0 };
    SelectObject(s_dc, s_font[font]);
    GetTextExtentPoint32A(s_dc, s, (int)strlen(s), &sz);
    return sz.cx;
}

/* s on the baseline y, from x; its width comes back. */
static int text(const Canvas* c, int font, int x, int y, const char* s, uint32_t rgb)
{
    const int w = text_width(font, s), base = PN_TEXT_H * 3 / 4, edge = 4;
    const int tw = w + 2 * edge < PN_TEXT_W ? w + 2 * edge : PN_TEXT_W;
    TEXTMETRICA tm;
    GetTextMetricsA(s_dc, &tm);
    const int top = base > tm.tmAscent ? base - tm.tmAscent : 0;
    const int end = base + tm.tmDescent < PN_TEXT_H ? base + tm.tmDescent : PN_TEXT_H;
    RECT r = { 0, top, tw, end };
    FillRect(s_dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
    TextOutA(s_dc, edge, base, s, (int)strlen(s));
    GdiFlush();
    for (int j = top; j < end; j++)
        for (int i = 0; i < tw; i++) {
            const uint32_t cov = (s_bits[(size_t)j * PN_TEXT_W + i] >> 8) & 0xFF;
            if (cov) dot(c, x + i - edge, y + j - base, rgb, (float)cov / 255.0f);
        }
    return w;
}

static void text_right(const Canvas* c, int font, int x1, int y, const char* s, uint32_t rgb)
{
    text(c, font, x1 - text_width(font, s), y, s, rgb);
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

/* --- the panel --- */

void rsx_panel_paint(const RsxPanel* p, float k, uint32_t* rgba, int stride, int maxw, int maxh, int* pw, int* ph)
{
    static const char* const label[RSX_PANEL_LOADS] = { "CPU", "GPU", "PPU", "SPU", "RSX" };
    *pw = *ph = 0;
    if (!text_ready(k)) return;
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
    const Canvas c = { rgba, stride, w, h };

    /* black glaze, most of the picture behind it kept out, and a clay line inside its edge */
    uint32_t glaze = 0;
    const Canvas one = { &glaze, 1, 1, 1 };
    dot(&one, 0, 0, PN_GLAZE, 0.88f);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) rgba[(size_t)y * stride + x] = glaze;
    fill(&c, in, in, w - in, in + line, PN_CLAY, 0.9f);
    fill(&c, in, h - in - line, w - in, h - in, PN_CLAY, 0.9f);
    fill(&c, in, in + line, in + line, h - in - line, PN_CLAY, 0.9f);
    fill(&c, w - in - line, in + line, w - in, h - in - line, PN_CLAY, 0.9f);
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
#endif
