/* The Button Style setting: see buttons.h. Shapes and hashes measured on the games' sheets
   (DESIGN.md, "Button prompts"); the glyphs are drawn here. */
#include "gpu/buttons.h"

#include "core/log.h"

#include <string.h>

static int style;

void buttons_set_style(int s) { style = s >= 0 && s < BUTTONS_STYLES ? s : BUTTONS_SWITCH; }

bool buttons_active(void) { return style != BUTTONS_SWITCH; }

/* ---- the prompts' shapes: per row, the first and last column that belong to it ---- */

enum { SHAPE_CIRCLE, SHAPE_BUMPER_L, SHAPE_BUMPER_R, SHAPE_TRIGGER, SHAPE_DISC, SHAPES };

#define SHAPE_MAX_H 18

typedef struct {
    int w, h;
    signed char first[SHAPE_MAX_H], last[SHAPE_MAX_H];
} shape;

static const shape shapes[SHAPES] = {
    /* a face button: a 15x13 circle (Prinny 1 and 2) */
    {15, 13, {5, 3, 2, 1, 1, 0, 0, 0, 1, 1, 2, 3, 5}, {9, 11, 12, 13, 13, 14, 14, 14, 13, 13, 12, 11, 9}},
    /* L and R: 18x12, slanted on the outer side (Prinny 2's prompt sheet) */
    {18, 12, {3, 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 1}, {17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17}},
    {18, 12, {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}, {14, 15, 16, 16, 17, 17, 17, 17, 17, 17, 17, 16}},
    /* L2 and R2 (ZL, ZR): an 18x12 frame */
    {18, 12, {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}, {17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17}},
    /* a face button in text: an 18x18 disc, shaded, with a soft-edged letter (Prinny 1's tutorial pages) */
    {18, 18, {6, 4, 3, 2, 1, 1, 0, 0, 0, 0, 0, 0, 1, 1, 2, 3, 4, 6},
     {11, 13, 14, 15, 16, 16, 17, 17, 17, 17, 17, 17, 16, 16, 15, 14, 13, 11}},
};

/* The game's labels, by the FNV-1a hash of their mask (1 where a pixel has the label's index, row by
   row over the shape's box). Found 2026-12-03 in Prinny 1 and 2 (1.0.0 and 1.0.3 alike). */
static const struct {
    int shape;
    uint64_t hash;
    int btn;
} known[] = {
    {SHAPE_CIRCLE, 0x340B563E07AFCE7Bull, BTN_A},   /* Prinny 1 */
    {SHAPE_CIRCLE, 0x3B164CCF0E9EC7B9ull, BTN_X},
    {SHAPE_CIRCLE, 0x2943BCEED91AD5DFull, BTN_Y},
    {SHAPE_CIRCLE, 0xEBD0EB5DD7A174C4ull, BTN_A},   /* Prinny 2's prompt sheet */
    {SHAPE_CIRCLE, 0xC4ACD6C17A5491B3ull, BTN_B},
    {SHAPE_CIRCLE, 0x1356221EE5451A3Eull, BTN_X},
    {SHAPE_CIRCLE, 0x2528B1FF1AC90C18ull, BTN_Y},
    {SHAPE_BUMPER_L, 0xA6C572F48A005891ull, BTN_L},   /* "L" */
    {SHAPE_BUMPER_R, 0x616E0AA2E03FC4C5ull, BTN_R},   /* "R" */
    {SHAPE_TRIGGER, 0xF84700E8B0E61FACull, BTN_ZL},   /* "L2" */
    {SHAPE_TRIGGER, 0x8B55BBE124183D41ull, BTN_ZR},   /* "R2" */
    {SHAPE_DISC, 0x83628A6A70110ED7ull, BTN_A},   /* Prinny 1's tutorial pages (2026-12-04) */
    {SHAPE_DISC, 0xF194562E6F3F8A2Aull, BTN_B},
    {SHAPE_DISC, 0x67BC999B81E153F5ull, BTN_X},
    {SHAPE_DISC, 0xDE6A46E15F52B7EDull, BTN_Y},
    {SHAPE_DISC, 0x99BB13BB762DE196ull, BTN_A},   /* Prinny 2's (its X is Prinny 1's) */
    {SHAPE_DISC, 0xC5355369D5146586ull, BTN_B},
    {SHAPE_DISC, 0xAD6AB12993866772ull, BTN_Y},
};

/* Circles whose letter has a soft edge (Prinny 2's tutorial pages, "Close" and "Next"), by the hash
   of their ink: 1 where a pixel is neither body nor outline. Their letter's own index isn't stable
   (indices tie, and one pixel of the Y's arm is index 0 in some uploads and 0x0A in others); the
   ink's shape is. Every index inside the letter's zone goes when one is redrawn, and they teach no
   letter (the others' hard letters serve them). */
static const struct {
    uint64_t ink;
    int btn;
} soft_known[] = {
    {0xA51BA3250937D813ull, BTN_A},
    {0x0696828E0D98F8E1ull, BTN_Y},
};

/* ---- the labels drawn, at the games' own stroke weights. Face buttons: the game's own letters wherever
   it has them (learned from its icons as sheets load, kept in memory only); otherwise 8x8 shapes with
   2-pixel strokes, as the games' letters. Shoulder labels: the game's own L or R is kept and only the
   second character is drawn, with 1-pixel strokes and the game's own shadow. ---- */

static const struct {
    const char *name;
    const char *rows[8];
} big[] = {
    {"A", {"..####..", ".##..##.", ".##..##.", "##....##", "########", "##....##", "##....##", "##....##"}},
    {"B", {"######..", "##...##.", "##...##.", "######..", "##....##", "##....##", "##....##", "#######."}},
    {"X", {"##....##", "##....##", ".##..##.", "..####..", "..####..", ".##..##.", "##....##", "##....##"}},
    {"Y", {"##....##", "##....##", ".##..##.", "..####..", "...##...", "...##...", "...##...", "...##..."}},
    {"cross", {"##....##", "###..###", ".######.", "..####..", "..####..", ".######.", "###..###", "##....##"}},
    {"circle", {"..####..", ".######.", "###..###", "##....##", "##....##", "###..###", ".######.", "..####.."}},
    {"square", {"########", "########", "##....##", "##....##", "##....##", "##....##", "########", "########"}},
    /* 9 wide, so the tip is one pixel on the circle's middle column */
    {"triangle", {"....#....", "...###...", "..##.##..", "..#...#..", ".##...##.", ".#.....#.", "#########", "#########"}},
};

/* the PlayStation shapes for the 18x18 disc: 10x10, 2-pixel strokes like its letters */
static const struct {
    const char *name;
    const char *rows[10];
} disc_glyphs[] = {
    {"cross", {"##......##", "###....###", ".###..###.", "..######..", "...####...", "...####...", "..######..", ".###..###.",
               "###....###", "##......##"}},
    {"circle", {"...####...", ".########.", ".##....##.", "##......##", "##......##", "##......##", "##......##", ".##....##.",
                ".########.", "...####..."}},
    {"square", {"##########", "##########", "##......##", "##......##", "##......##", "##......##", "##......##", "##......##",
                "##########", "##########"}},
    {"triangle", {"....##....", "...####...", "...####...", "..##..##..", "..##..##..", ".##....##.", ".##....##.", "##......##",
                  "##########", "##########"}},
};

/* second characters of shoulder labels: 8 rows tall beside a bumper's L or R, 6 in place of a trigger's "2" */
static const struct {
    char c;
    int rows_n;
    const char *rows[8];
} chars[] = {
    {'B', 8, {"####.", "#...#", "#...#", "####.", "#...#", "#...#", "#...#", "####."}},
    {'1', 8, {".#.", "##.", ".#.", ".#.", ".#.", ".#.", ".#.", "###"}},
    {'T', 6, {"#####", "..#..", "..#..", "..#..", "..#..", "..#.."}},
};

/* the game's face letters, learned from its own icons (1 where the letter's index is) */
static struct {
    bool have;
    uint8_t m[13][15];
} learned[4];
/* the same for the 18x18 disc: 1 the letter's index, 2 its soft edge */
static struct {
    bool have;
    uint8_t m[18][18];
} learned_disc[4];
static bool relearn;   /* a letter was learned after sheets that may have wanted it were uploaded */

bool buttons_take_relearn(void)
{
    bool r = relearn;
    relearn = false;
    return r;
}

const char *buttons_label(int s, int btn)
{
    /* the gamepad acts by position, as a Switch controller: the Switch's A (right) is the Xbox's B and
       the PlayStation's circle, its B (bottom) the Xbox's A and the cross */
    static const char *const xbox[BTN_COUNT] = {"B", "A", "Y", "X", "LB", "RB", "LT", "RT"};
    static const char *const ps[BTN_COUNT] = {"circle", "cross", "triangle", "square", "L1", "R1", NULL, NULL};
    if (btn < 0 || btn >= BTN_COUNT) return NULL;
    switch (s) {
    case BUTTONS_XBOX: return xbox[btn];
    case BUTTONS_PLAYSTATION: return ps[btn];
    default: return NULL;
    }
}

/* ---- finding and redrawing ---- */

static bool inside(const shape *sh, int x, int y) { return y >= 0 && y < sh->h && x >= sh->first[y] && x <= sh->last[y]; }

static bool matches(const uint8_t *idx, int w, int h, int stride, int x0, int y0, const shape *sh)
{
    int holes = 0;   /* index-0 pixels well inside: a letter may use index 0 (Prinny 2's tutorial "Next") */
    if (x0 + sh->w > w || y0 + sh->h > h) return false;
    for (int y = -1; y <= sh->h; y++) {
        if (y0 + y < 0 || y0 + y >= h) continue;
        const uint8_t *row = idx + (size_t)(y0 + y) * (size_t)stride;
        for (int x = -1; x <= sh->w; x++) {
            bool in = y >= 0 && y < sh->h && x >= 0 && x < sh->w && inside(sh, x, y);
            if (x0 + x < 0 || x0 + x >= w) continue;
            if (in && !row[x0 + x] && y > 0 && y < sh->h - 1 && x > sh->first[y] && x < sh->last[y] && ++holes <= 2) continue;
            if ((row[x0 + x] != 0) != in) return false;
        }
    }
    return true;
}

/* The zone where a label sits, inside the shape's frame. */
static void zone(int s, int *x0, int *y0, int *x1, int *y1)
{
    if (s == SHAPE_CIRCLE) { *x0 = 3; *y0 = 2; *x1 = 11; *y1 = 10; }
    else { *x0 = 2; *y0 = 2; *x1 = shapes[s].w - 3; *y1 = shapes[s].h - 3; }
}

static int most_common(const int *count, int a, int b, int c)
{
    int best = -1;
    for (int i = 1; i < 256; i++)
        if (i != a && i != b && i != c && count[i] && (best < 0 || count[i] > count[best])) best = i;
    return best;
}

typedef struct {
    uint8_t *p;   /* the shape's top-left */
    int stride;
} view;

static uint8_t *at(view v, int x, int y) { return v.p + (size_t)y * (size_t)v.stride + (size_t)x; }

/* The outline, body and label indices of the shape at v, and the label's hash; false if it has no label. */
static bool analyse(view v, int s, int *outline, int *body, int *label, uint64_t *hash)
{
    const shape *sh = &shapes[s];
    int count[256] = {0}, x0, y0, x1, y1;
    *outline = *at(v, sh->w / 2, sh->h - 1);
    for (int y = 0; y < sh->h; y++)
        for (int x = sh->first[y]; x <= sh->last[y]; x++) count[*at(v, x, y)]++;
    if ((*body = most_common(count, *outline, 0, 0)) < 0) return false;
    memset(count, 0, sizeof count);
    zone(s, &x0, &y0, &x1, &y1);
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) count[*at(v, x, y)]++;
    if ((*label = most_common(count, *outline, *body, 0)) < 0) return false;
    *hash = 0xcbf29ce484222325ull;
    for (int y = 0; y < sh->h; y++)
        for (int x = 0; x < sh->w; x++) *hash = (*hash ^ (uint64_t)(*at(v, x, y) == *label)) * 0x100000001b3ull;
    return true;
}

static bool near_index(view v, const shape *sh, int x, int y, int index)
{
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++) {
            int xx = x + dx, yy = y + dy;
            if (yy >= 0 && yy < sh->h && xx >= 0 && xx < sh->w && *at(v, xx, yy) == index) return true;
        }
    return false;
}

static void redraw_face(view v, int outline, int body, int label, bool soft, const char *name)
{
    const shape *sh = &shapes[SHAPE_CIRCLE];
    int g = -1, letter = name[1] ? -1 : name[0] == 'A' ? BTN_A : name[0] == 'B' ? BTN_B : name[0] == 'X' ? BTN_X : BTN_Y;
    for (int i = 0; i < (int)(sizeof big / sizeof big[0]); i++)
        if (!strcmp(big[i].name, name)) g = i;
    if (g < 0) return;
    if (soft) {   /* a soft letter's core: its commonest ink index; on a tie, the one touching the body less */
        int ink[256] = {0}, touch[256] = {0};
        label = -1;
        for (int y = 2; y <= 10; y++)
            for (int x = 3; x <= 12; x++) {
                int p = *at(v, x, y);
                if (p == body || p == outline || !p || (x <= 5 && y <= 4 && near_index(v, sh, x, y, outline))) continue;
                ink[p]++;
                if (near_index(v, sh, x, y, body)) touch[p]++;
            }
        for (int i = 1; i < 256; i++)
            if (ink[i] && (label < 0 || ink[i] > ink[label] || (ink[i] == ink[label] && touch[i] < touch[label]))) label = i;
        if (label < 0) return;
    }
    /* the old letter goes (a soft one with its edge); in the top-left corner, pixels touching the
       outline are the circle's highlight (Prinny 2 draws it in the letter's colour) */
    for (int y = 2; y <= 10; y++)
        for (int x = 3; x <= 12; x++) {
            int p = *at(v, x, y);
            if ((soft ? p != body && p != outline : p == label) && !(x <= 5 && y <= 4 && near_index(v, sh, x, y, outline)))
                *at(v, x, y) = (uint8_t)body;
        }
    if (letter >= 0 && learned[letter].have) {   /* the game's own letter */
        for (int y = 0; y < sh->h; y++)
            for (int x = sh->first[y]; x <= sh->last[y]; x++)
                if (learned[letter].m[y][x] && *at(v, x, y) != outline) *at(v, x, y) = (uint8_t)label;
        return;
    }
    for (int y = 0; y < 8; y++)
        for (int x = 0, n = (int)strlen(big[g].rows[y]), x0 = n > 8 ? 3 : 4; x < n; x++) {
            uint8_t *p = at(v, x0 + x, 3 + y);
            if (big[g].rows[y][x] == '#' && *p && *p != outline) *p = (uint8_t)label;
        }
}

/* A shoulder label: the game's first character (L or R) stays, the second is replaced or added. */
static void redraw_shoulder(view v, int s, int outline, int body, int label, const char *name)
{
    int x0, y0, x1, y1, shade = -1, sdy = 0, nch = 0, cx0[4], cx1[4], cy0 = 99, cy1 = -1, c = -1;
    zone(s, &x0, &y0, &x1, &y1);
    {   /* the game's shadow: an index right of, or right and below, each stroke */
        static int count[2][256];
        memset(count, 0, sizeof count);
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++)
                if (*at(v, x, y) == label)
                    for (int o = 0; o < 2; o++)
                        if (x + 1 <= x1 && y + o <= y1) count[o][*at(v, x + 1, y + o)]++;
        for (int o = 0; o < 2; o++) {
            int best = most_common(count[o], outline, body, label);
            if (best >= 0 && count[o][best] >= 3 && (shade < 0 || count[o][best] > count[sdy][shade])) { shade = best; sdy = o; }
        }
    }
    for (int x = x0; x <= x1; x++) {   /* the characters: runs of columns with label pixels */
        bool any = false;
        for (int y = y0; y <= y1; y++)
            if (*at(v, x, y) == label) {
                any = true;
                cy0 = y < cy0 ? y : cy0;
                cy1 = y > cy1 ? y : cy1;
            }
        if (any && (x == x0 || nch == 0 || cx1[nch - 1] != x - 1)) {
            if (nch == 4) return;
            cx0[nch] = cx1[nch] = x;
            nch++;
        } else if (any) cx1[nch - 1] = x;
    }
    for (int i = 0; i < (int)(sizeof chars / sizeof chars[0]); i++)
        if (chars[i].c == name[1]) c = i;
    if (nch < 1 || nch > 2 || c < 0 || name[1] == 0) return;
    {
        int keep_w = cx1[0] - cx0[0] + 1, add_w = (int)strlen(chars[c].rows[0]), add_x, add_y, n = chars[c].rows_n;
        if (nch == 2) {   /* a trigger: the second character goes, the new one takes its place */
            for (int y = y0; y <= y1; y++)
                for (int x = cx0[1]; x <= x1; x++)
                    if (*at(v, x, y) == label || *at(v, x, y) == shade) *at(v, x, y) = (uint8_t)body;
            add_x = cx0[1];
            add_y = cy1 - n + 1;
        } else {   /* a bumper: its letter moves left to make room, the pair centred where it was */
            static uint8_t old[12][18];
            int shift = ((cx0[0] + cx1[0] + 1) / 2 - (keep_w + 2 + add_w) / 2) - cx0[0];   /* <= 0 */
            if (cx0[0] + shift < x0) shift = x0 - cx0[0];
            for (int y = 0; y < shapes[s].h; y++)
                for (int x = 0; x < shapes[s].w; x++) old[y][x] = *at(v, x, y);
            for (int y = y0; y <= y1; y++)
                for (int x = cx0[0]; x <= cx1[0] + 1 && x <= x1; x++)
                    if (old[y][x] == label || old[y][x] == shade) *at(v, x, y) = (uint8_t)body;
            for (int y = y0; y <= y1; y++)
                for (int x = cx0[0]; x <= cx1[0] + 1 && x <= x1; x++)
                    if ((old[y][x] == label || old[y][x] == shade) && x + shift >= x0) *at(v, x + shift, y) = old[y][x];
            add_x = cx1[0] + shift + 3;
            add_y = cy1 - n + 1;
        }
        for (int pass = 0; pass < 2; pass++)
            for (int y = 0; y < n; y++)
                for (int x = 0; x < add_w; x++) {
                    int px = add_x + x, py = add_y + y;
                    if (chars[c].rows[y][x] != '#' || px < x0 || px > x1 || py < y0 || py > y1) continue;
                    if (pass == 0) *at(v, px, py) = (uint8_t)label;
                    else if (shade >= 0 && px + 1 <= x1 && py + sdy <= y1 && *at(v, px + 1, py + sdy) == body)
                        *at(v, px + 1, py + sdy) = (uint8_t)shade;
                }
    }
}

/* The 18x18 disc: its body (the commonest index), its rim (the indices on its edge) and the highlight
   in its top-left corner (x + y < 9) are the disc; the rest that differs from the body is ink: the
   letter and its soft edge. The letter's index is the ink index that touches the body least (its soft
   edge always does). Measured on Prinny 1's tutorial sheet (DESIGN.md, "Button prompts"). */
static bool disc_ink(view v, int body, const bool *rim, int x, int y)
{
    int p = *at(v, x, y);
    return inside(&shapes[SHAPE_DISC], x, y) && x + y >= 9 && p != body && !rim[p];
}

static bool analyse_disc(view v, int *body, int *label, int *edge, bool *rim, uint64_t *hash)
{
    const shape *sh = &shapes[SHAPE_DISC];
    int count[256] = {0}, touch[256] = {0}, ink[256] = {0};
    memset(rim, 0, 256 * sizeof *rim);
    for (int y = 0; y < sh->h; y++) {
        rim[*at(v, sh->first[y], y)] = rim[*at(v, sh->last[y], y)] = true;
        for (int x = sh->first[y]; x <= sh->last[y]; x++) count[*at(v, x, y)]++;
    }
    if ((*body = most_common(count, 0, 0, 0)) < 0) return false;
    rim[*body] = false;
    for (int y = 0; y < sh->h; y++)
        for (int x = sh->first[y]; x <= sh->last[y]; x++) {
            static const int d[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
            int p = *at(v, x, y);
            if (!disc_ink(v, *body, rim, x, y)) continue;
            ink[p]++;
            for (int k = 0; k < 4; k++)
                if (inside(sh, x + d[k][0], y + d[k][1]) && *at(v, x + d[k][0], y + d[k][1]) == *body) { touch[p]++; break; }
        }
    *label = *edge = -1;
    for (int i = 1; i < 256; i++)
        if (ink[i] && (*label < 0 || touch[i] * ink[*label] < touch[*label] * ink[i])) *label = i;
    if (*label < 0) return false;   /* an empty disc */
    for (int i = 1; i < 256; i++)
        if (ink[i] && i != *label && (*edge < 0 || ink[i] > ink[*edge])) *edge = i;
    *hash = 0xcbf29ce484222325ull;
    for (int y = 0; y < sh->h; y++)
        for (int x = 0; x < sh->w; x++) *hash = (*hash ^ (uint64_t)(*at(v, x, y) == *label)) * 0x100000001b3ull;
    return true;
}

static void redraw_disc(view v, int body, int label, int edge, const bool *rim, const char *name)
{
    const shape *sh = &shapes[SHAPE_DISC];
    int letter = name[1] ? -1 : name[0] == 'A' ? BTN_A : name[0] == 'B' ? BTN_B : name[0] == 'X' ? BTN_X : BTN_Y, g = -1;
    for (int y = 0; y < sh->h; y++)   /* the old letter and its edge go */
        for (int x = 0; x < sh->w; x++) {
            if (disc_ink(v, body, rim, x, y)) *at(v, x, y) = (uint8_t)body;
        }
    if (letter >= 0 && learned_disc[letter].have) {   /* the game's own letter, with its own soft edge */
        for (int y = 0; y < sh->h; y++)
            for (int x = 0; x < sh->w; x++)
                if (learned_disc[letter].m[y][x] && *at(v, x, y) == body && x + y >= 9)
                    *at(v, x, y) = (uint8_t)(learned_disc[letter].m[y][x] == 1 ? label : edge >= 0 ? edge : label);
        return;
    }
    for (int i = 0; i < (int)(sizeof disc_glyphs / sizeof disc_glyphs[0]); i++)
        if (!strcmp(disc_glyphs[i].name, name)) g = i;
    for (int pass = 0; pass < 2; pass++)   /* the strokes, then the soft edge left of them, as the game's */
        for (int y = 0; y < 10; y++)
            for (int x = 0; x < 10; x++) {
                bool on = false;
                int px = 4 + x, py = 4 + y;
                if (g >= 0) on = disc_glyphs[g].rows[y][x] == '#';
                else if (y < 8 && x < 8) {   /* a letter the game never showed in a disc: its 8x8 form */
                    for (int k = 0; k < (int)(sizeof big / sizeof big[0]); k++)
                        if (!strcmp(big[k].name, name) && (int)strlen(big[k].rows[y]) > x) on = big[k].rows[y][x] == '#';
                    px = 5 + x;
                    py = 5 + y;
                }
                if (!on) continue;
                if (pass == 0) *at(v, px, py) = (uint8_t)label;
                else if (edge >= 0 && *at(v, px - 1, py) == body) *at(v, px - 1, py) = (uint8_t)edge;
            }
}

/* Counts the shapes (patch false), or learns the game's letters found and rewrites the recognised
   prompts, and counts those. */
static int scan(uint8_t *idx, int w, int h, int stride, bool patch)
{
    enum { MAX_HITS = 64 };
    static struct {
        view v;
        int s, outline, body, label, edge, btn;
        bool rim[256], soft;
    } hit[MAX_HITS];
    int found = 0, hits = 0, rewritten = 0;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = idx + (size_t)y * (size_t)stride;
        for (int x = 0; x < w; x++)
            for (int s = 0; s < SHAPES; s++) {
                const shape *sh = &shapes[s];
                int fx = x + sh->first[0], outline = 0, body, label, edge = -1;
                uint64_t hash;
                static bool rim[256];
                view v = {idx + (size_t)y * (size_t)stride + (size_t)x, stride};
                /* quick test: the top row starts here, after a blank pixel */
                if (fx >= w || !row[fx] || (fx > 0 && row[fx - 1])) continue;
                if (!matches(idx, w, h, stride, x, y, sh)) continue;
                found++;
                if (!patch) continue;
                if (s == SHAPE_DISC ? !analyse_disc(v, &body, &label, &edge, rim, &hash) : !analyse(v, s, &outline, &body, &label, &hash))
                    continue;
                {
                    int b = -1;
                    bool soft = false;
                    uint64_t ink = 0xcbf29ce484222325ull;
                    if (s == SHAPE_CIRCLE)
                        for (int yy = 0; yy < sh->h; yy++)
                            for (int xx = 0; xx < sh->w; xx++) {
                                int p = *at(v, xx, yy);
                                ink = (ink ^ (uint64_t)(inside(sh, xx, yy) && p != body && p != outline)) * 0x100000001b3ull;
                            }
                    LOGT(SUB_GPU, "button prompt: shape %d at %d,%d, label hash 0x%016llX, ink 0x%016llX", s, x, y,
                         (unsigned long long)hash, (unsigned long long)ink);
                    for (int k = 0; k < (int)(sizeof known / sizeof known[0]) && b < 0; k++)
                        if (known[k].shape == s && known[k].hash == hash) b = known[k].btn;
                    for (int k = 0; k < (int)(sizeof soft_known / sizeof soft_known[0]) && b < 0 && s == SHAPE_CIRCLE; k++)
                        if (soft_known[k].ink == ink) {
                            b = soft_known[k].btn;
                            soft = true;
                        }
                    if (b < 0) continue;
                    if (s == SHAPE_DISC && !learned_disc[b].have) {
                        for (int yy = 0; yy < sh->h; yy++)
                            for (int xx = 0; xx < sh->w; xx++)
                                learned_disc[b].m[yy][xx] = (uint8_t)(*at(v, xx, yy) == label ? 1 : *at(v, xx, yy) == edge ? 2 : 0);
                        learned_disc[b].have = true;
                        relearn = true;
                    }
                    if (s == SHAPE_CIRCLE && !learned[b].have && !soft) {
                        for (int yy = 0; yy < sh->h; yy++)
                            for (int xx = 0; xx < sh->w; xx++) learned[b].m[yy][xx] = *at(v, xx, yy) == label;
                        learned[b].have = true;
                        relearn = true;
                    }
                    if (hits < MAX_HITS) {
                        hit[hits].v = v;
                        hit[hits].s = s;
                        hit[hits].outline = outline;
                        hit[hits].body = body;
                        hit[hits].label = label;
                        hit[hits].edge = edge;
                        memcpy(hit[hits].rim, rim, sizeof rim);
                        hit[hits].btn = b;
                        hit[hits].soft = soft;
                        hits++;
                    }
                }
            }
    }
    for (int i = 0; i < hits; i++) {   /* after learning, so a sheet's own letters serve its other icons */
        const char *name = buttons_label(style, hit[i].btn);
        if (!name) continue;
        if (hit[i].s == SHAPE_DISC) redraw_disc(hit[i].v, hit[i].body, hit[i].label, hit[i].edge, hit[i].rim, name);
        else if (hit[i].s == SHAPE_CIRCLE) redraw_face(hit[i].v, hit[i].outline, hit[i].body, hit[i].label, hit[i].soft, name);
        else redraw_shoulder(hit[i].v, hit[i].s, hit[i].outline, hit[i].body, hit[i].label, name);
        rewritten++;
    }
    return patch ? rewritten : found;
}

int buttons_count_shapes(const uint8_t *idx, int w, int h, int stride) { return scan((uint8_t *)idx, w, h, stride, false); }

int buttons_patch(uint8_t *idx, int w, int h, int stride)
{
    if (!buttons_active() || !idx || w < 15 || h < 12) return 0;
    return scan(idx, w, h, stride, true);
}
