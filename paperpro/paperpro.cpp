/*
 * paperpro.cpp: a front end for the reMarkable Paper Pro (1620x2160
 * e-ink), run by AppLoad as an external "qtfb" app.
 *
 * Drawing: QPainter into a QImage that wraps AppLoad's shared-memory
 * framebuffer (RGB888). In colour mode (the default), each puzzle's
 * saturated colours are moved to the six colours the colour e-ink shows
 * without dithering (eink.h), keeping the pure ones where they are; its
 * near-greys stay grey. In grey mode every colour becomes its
 * luminance. Either way the puzzle's background is white. "Symbols"
 * hatches every coloured fill with a black pattern per colour.
 *
 * E-ink: no animations or completion flashes (midend_skip_animations),
 * partial updates of just the changed rectangle after a move, and a
 * full refresh on a new game, a menu, or the Refresh button.
 *
 * Input: a tap (finger or pen) is a left click; a long press (0.45 s)
 * or a tap with "Right" mode on is a right click; a drag is a drag. The
 * buttons a puzzle asks for (midend_request_keys: digits, Clear, ...)
 * are an on-screen keypad.
 *
 * The game in progress for every puzzle is saved after each move in
 * $PUZZLES_SAVE_DIR (default ~/.local/share/sgt-puzzles) and restored
 * on start.
 *
 * Test mode, with no AppLoad: `puzzles --script FILE --out DIR` runs
 * the commands in FILE (see run_script) against an off-screen image
 * and writes PNG screenshots.
 */

#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QTextStream>

#include <functional>
#include <string>
#include <vector>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstdarg>
#include <ctime>
#include <poll.h>
#include <unistd.h>
#include <sys/stat.h>

#include "qtfb.h"
#include "eink.h"

extern "C" {
#include "puzzles.h"
}
#undef min
#undef max
#include <algorithm>

struct GameInfo { const game *g; const char *display; const char *objective; };
static const GameInfo gameinfo[] = {
#include "paperpro-info.h"
};
static const int ngameinfo = sizeof(gameinfo) / sizeof(gameinfo[0]);

/* The name a newspaper would use, where it differs. */
static const char *alias_for(const char *name)
{
    static const struct { const char *n, *a; } t[] = {
        {"Solo", "Sudoku"}, {"Pattern", "Nonogram"}, {"Keen", "KenKen"},
        {"Towers", "Skyscrapers"}, {"Unequal", "Futoshiki"},
        {"Light Up", "Akari"}, {"Bridges", "Hashiwokakero"},
        {"Loopy", "Slitherlink"}, {"Filling", "Fillomino"},
        {"Singles", "Hitori"}, {"Range", "Kurodoko"},
        {"Rectangles", "Shikaku"}, {"Pearl", "Masyu"},
        {"Galaxies", "Tentai Show"}, {"Slant", "Gokigen Naname"},
        {"Mines", "Minesweeper"}, {"Signpost", "Arrow path"},
        {"Tents", "Tents and trees"}, {"Mosaic", "Fill-a-pix"},
        {"Undead", "Haunted mirror"}, {"Tracks", "Train tracks"},
        {"Dominosa", "Domino search"}, {"Magnets", "Magnets"},
        {"Palisade", "Nawabari"}, {"Net", "FreeNet"},
    };
    for (auto &e : t)
        if (!strcmp(e.n, name)) return e.a;
    return nullptr;
}

static const int W = 1620, H = 2160;
static const int TOOLBAR_H = 150, INFO_H = 140, MODE_H = 140, KEY_H = 150;
static const int MARGIN = 24;
static const double LONG_PRESS = 0.45;   /* seconds */
static const int MOVE_SLOP = 24;          /* pixels (about 2.7 mm) */

static bool test_mode = false;
static double test_clock = 1000.0;
static unsigned test_seed = 1;

static double now()
{
    if (test_mode) return test_clock;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

struct Button {
    QRect r;
    QString label;
    std::function<void()> act;
    bool on = false, enabled = true;
    int fontPx = 46;
};

enum Screen { GAME, MENU_GAMES, MENU_TYPE };

struct blitter { QImage img; int w, h; };

struct frontend {
    QImage fb;
    QPainter *p = nullptr;
    qtfb::Connection *conn = nullptr;
    QString sans, mono;

    midend *me = nullptr;
    const game *g = nullptr;
    std::vector<QColor> cols;
    std::vector<int> cslot;        /* each colour's e-ink slot, or -1 */
    bool colour = true;            /* settings, saved in saveDir/settings */
    bool symbols = false;
    QRect area;                    /* puzzle on screen */
    key_label *keys = nullptr;
    int nkeys = 0;

    Screen screen = GAME;
    struct preset_menu *menuLevel = nullptr;  /* for MENU_TYPE */
    std::vector<Button> buttons;
    bool rightMode = false;

    std::vector<QRect> dirty;
    bool full = false, fullRefresh = false;
    bool timerOn = false;
    double lastTick = 0;
    QString statusText;
    bool infoDirty = false;
    int lastStatus = 0;

    /* gesture */
    enum { NONE, PENDING, LEFT, RIGHT, BUTTON } gs = NONE;
    int gdev = -1;
    bool gpen = false;
    QPoint gstart, glast;
    bool gmoved = false;
    double gt0 = 0, lastPen = -10;
    int gbutton = -1;

    QString saveDir;
    bool quit = false;              /* the Quit button: leave the main loop */
    std::vector<QRect> updateLog;   /* test mode: partial updates sent */
};

static frontend *FE(drawing *dr) { return GET_HANDLE_AS_TYPE(dr, frontend); }

/* Changed areas, merged where they touch, each sent as its own partial
 * update so that a move and a toolbar button don't refresh all between. */
static void add_dirty(frontend *fe, QRect r)
{
    r &= QRect(0, 0, 1620, 2160);
    if (r.isEmpty()) return;
    bool merged = true;
    while (merged) {
        merged = false;
        for (size_t i = 0; i < fe->dirty.size(); i++) {
            if (fe->dirty[i].adjusted(-16, -16, 16, 16).intersects(r)) {
                r |= fe->dirty[i];
                fe->dirty.erase(fe->dirty.begin() + i);
                merged = true;
                break;
            }
        }
    }
    fe->dirty.push_back(r);
}

/* ---------------------------------------------------------------------
 * Colours. A colour with little chroma is a grey: its luminance, scaled
 * so the puzzle's background is white. A saturated colour takes one of
 * the six e-ink slots (eink.h): closest hue first, so pure red stays
 * red, and two colours never share a slot. Every other colour (a light
 * tint, a dark one, one with no free slot within 40 degrees of its hue)
 * stays the grey it is in grey mode: colour mode changes only what gets
 * a clean e-ink colour. Grey mode draws every colour as its luminance, as before.
 */

/* Greys chosen for paper, where a game's own colour reads badly. */
static const struct { const char *game; int index; float grey; } colour_overrides[] = {
    {"Pattern", 4, 0.8f},     /* unknown squares: light, as on paper */
    {"Loopy", 2, 0.7f},       /* undecided lines: yellow is faint on e-ink */
};
static const float CHROMA_MIN = 0.25f;

/* Slots chosen by hand where a puzzle's colours are its pieces: the
 * colours a game uses first get the clean e-ink colours (slots: 0 red,
 * 1 yellow, 2 green, 3 cyan, 4 blue, 5 magenta). */
static const struct { const char *game; int first; int slot[6]; } slot_overrides[] = {
    /* red, yellow, green, blue, orange, purple */
    {"Flood", 2, {0, 1, 2, 4, 3, 5}},
    {"Guess", 6, {0, 1, 2, 4, 3, 5}},
    /* blue, dark green, red, olive, magenta, teal */
    {"Same Game", 1, {4, 2, 0, 1, 5, 3}},
    /* the four map colours: light corners, so marks on them read */
    {"Map", 2, {1, 3, 5, 2, -1, -1}},
};

static float hue_of(const float *c)
{
    float r = c[0], g = c[1], b = c[2];
    float mx = std::max(r, std::max(g, b)), mn = std::min(r, std::min(g, b));
    float d = mx - mn;
    if (d <= 0) return 0;
    float h;
    if (mx == r) h = std::fmod((g - b) / d, 6.0f);
    else if (mx == g) h = (b - r) / d + 2;
    else h = (r - g) / d + 4;
    h *= 60;
    return h < 0 ? h + 360 : h;
}

static void make_colours(frontend *fe)
{
    int n;
    float *c = midend_colours(fe->me, &n);
    auto lum = [&](int i) {
        return 0.299f * c[3*i] + 0.587f * c[3*i+1] + 0.114f * c[3*i+2];
    };
    auto chroma = [&](int i) {
        return std::max(c[3*i], std::max(c[3*i+1], c[3*i+2])) -
               std::min(c[3*i], std::min(c[3*i+1], c[3*i+2]));
    };
    float bg = lum(0);
    if (bg < 0.05f) bg = 1.0f;
    fe->cols.clear();
    fe->cslot.assign(n, -1);

    /* Slots for the saturated colours, the closest (colour, slot) first. */
    std::vector<bool> used(eink::NSLOTS, false);
    std::vector<bool> chromatic(n, false);
    for (int i = 1; i < n; i++) chromatic[i] = chroma(i) >= CHROMA_MIN;
    for (auto &o : slot_overrides) {
        if (strcmp(o.game, fe->g->name)) continue;
        for (int k = 0; k < 6; k++) {
            int i = o.first + k;
            if (i >= n || o.slot[k] < 0) continue;
            fe->cslot[i] = o.slot[k];
            chromatic[i] = true;
            used[o.slot[k]] = true;
        }
    }
    /* Light tints (grass, say) and dark colours (text, mostly) take no
     * slot: the slot colour would be far lighter or darker than meant. */
    std::vector<bool> canSlot(n, false);
    for (int i = 1; i < n; i++) {
        float mn = std::min(c[3*i], std::min(c[3*i+1], c[3*i+2]));
        float mx = std::max(c[3*i], std::max(c[3*i+1], c[3*i+2]));
        canSlot[i] = chromatic[i] && mn < 0.4f && mx >= 0.7f;
        for (auto &o : colour_overrides)
            if (!strcmp(o.game, fe->g->name) && o.index == i) canSlot[i] = false;
    }
    for (;;) {
        int bi = -1, bs = -1;
        float bd = 1e9f;
        for (int i = 1; i < n; i++) {
            if (!canSlot[i] || fe->cslot[i] >= 0) continue;
            float h = hue_of(&c[3*i]);
            for (int s = 0; s < eink::NSLOTS; s++) {
                if (used[s]) continue;
                float d = std::fabs(h - 60.0f * s);
                d = std::min(d, 360 - d);
                if (d > 40) continue;      /* no slot near its hue: keep it */
                d -= chroma(i) * 0.01f;    /* ties: the more saturated */
                if (d < bd) { bd = d; bi = i; bs = s; }
            }
        }
        if (bi < 0) break;
        /* Equal colours (a game may repeat one) share the slot. */
        for (int i = 1; i < n; i++)
            if (canSlot[i] && fe->cslot[i] < 0 &&
                c[3*i] == c[3*bi] && c[3*i+1] == c[3*bi+1] && c[3*i+2] == c[3*bi+2])
                fe->cslot[i] = bs;
        used[bs] = true;
    }

    for (int i = 0; i < n; i++) {
        float raw = lum(i), l = raw / bg;
        if (l > 1) l = 1;
        /* A colour a little darker than the background (faint grid
         * lines, say) stays visibly grey on e-ink. */
        if (i > 0 && raw < bg - 0.01f && l > 0.8f) l = 0.8f;
        for (auto &o : colour_overrides)
            if (!strcmp(o.game, fe->g->name) && o.index == i) l = o.grey;
        int v = (int)std::lround(l * 15) * 17;   /* 16 e-ink greys */
        QColor q(v, v, v);
        if (fe->colour && fe->cslot[i] >= 0) q = eink::slotColour(fe->cslot[i]);
        fe->cols.push_back(q);
    }
    sfree(c);
}

/* With symbols on, a filled shape of a slotted colour gets its hatch. */
static void hatch_fill(frontend *fe, int colour, const std::function<void(QPainter *)> &draw)
{
    if (!fe->symbols || colour < 0 || colour >= (int)fe->cslot.size() ||
        fe->cslot[colour] < 0) return;
    QPainter *p = fe->p;
    p->save();
    p->setRenderHint(QPainter::Antialiasing, false);
    p->setPen(Qt::NoPen);
    p->setBrush(eink::hatch(fe->cslot[colour]));
    p->setBrushOrigin(-fe->area.x(), -fe->area.y());
    draw(p);
    p->restore();
}

static QColor col(frontend *fe, int i)
{
    if (i < 0 || i >= (int)fe->cols.size()) return Qt::black;
    return fe->cols[i];
}

/* ---------------------------------------------------------------------
 * The drawing API.
 */
static void pp_start_draw(drawing *dr)
{
    frontend *fe = FE(dr);
    if (!fe->p) fe->p = new QPainter(&fe->fb);
    fe->p->resetTransform();
    fe->p->translate(fe->area.x(), fe->area.y());
    fe->p->setClipRect(0, 0, fe->area.width(), fe->area.height());
    fe->p->setRenderHint(QPainter::Antialiasing, false);
}

static void pp_end_draw(drawing *dr)
{
    frontend *fe = FE(dr);
    if (fe->p) { fe->p->end(); delete fe->p; fe->p = nullptr; }
}

static void pp_clip(drawing *dr, int x, int y, int w, int h)
{
    frontend *fe = FE(dr);
    QRect r = QRect(x, y, w, h) & QRect(0, 0, fe->area.width(), fe->area.height());
    fe->p->setClipRect(r);
}

static void pp_unclip(drawing *dr)
{
    frontend *fe = FE(dr);
    fe->p->setClipRect(0, 0, fe->area.width(), fe->area.height());
}

static void pp_draw_update(drawing *dr, int x, int y, int w, int h)
{
    frontend *fe = FE(dr);
    QRect r = QRect(x + fe->area.x(), y + fe->area.y(), w, h) & fe->area;
    add_dirty(fe, r);
}

static void pp_draw_rect(drawing *dr, int x, int y, int w, int h, int colour)
{
    frontend *fe = FE(dr);
    fe->p->setRenderHint(QPainter::Antialiasing, false);
    fe->p->fillRect(x, y, w, h, col(fe, colour));
    hatch_fill(fe, colour, [&](QPainter *p) { p->drawRect(x, y, w, h); });
}

static void pp_draw_line(drawing *dr, int x1, int y1, int x2, int y2, int colour)
{
    frontend *fe = FE(dr);
    QPainter *p = fe->p;
    p->setRenderHint(QPainter::Antialiasing, false);
    p->setPen(QPen(col(fe, colour), 0));
    p->drawLine(x1, y1, x2, y2);
    p->drawPoint(x1, y1);
    p->drawPoint(x2, y2);
}

static void pp_draw_thick_line(drawing *dr, float t, float x1, float y1,
                               float x2, float y2, int colour)
{
    frontend *fe = FE(dr);
    QPainter *p = fe->p;
    p->setRenderHint(QPainter::Antialiasing, true);
    p->setPen(QPen(col(fe, colour), t, Qt::SolidLine, Qt::FlatCap));
    p->drawLine(QPointF(x1 + 0.5, y1 + 0.5), QPointF(x2 + 0.5, y2 + 0.5));
}

static void pp_draw_polygon(drawing *dr, const int *coords, int n,
                            int fill, int outline)
{
    frontend *fe = FE(dr);
    QPainter *p = fe->p;
    QPolygon poly;
    for (int i = 0; i < n; i++) poly << QPoint(coords[2*i], coords[2*i+1]);
    p->setRenderHint(QPainter::Antialiasing, false);
    if (fill >= 0) {
        p->setPen(Qt::NoPen);
        p->setBrush(col(fe, fill));
        p->drawPolygon(poly);
        hatch_fill(fe, fill, [&](QPainter *q) { q->drawPolygon(poly); });
    }
    p->setBrush(Qt::NoBrush);
    p->setPen(QPen(col(fe, outline), 0));
    p->drawPolygon(poly);
}

static void pp_draw_circle(drawing *dr, int cx, int cy, int r,
                           int fill, int outline)
{
    frontend *fe = FE(dr);
    QPainter *p = fe->p;
    p->setRenderHint(QPainter::Antialiasing, true);
    p->setPen(QPen(col(fe, outline), 1));
    if (fill >= 0) p->setBrush(col(fe, fill)); else p->setBrush(Qt::NoBrush);
    p->drawEllipse(QPointF(cx + 0.5, cy + 0.5), r, r);
    p->setBrush(Qt::NoBrush);
    if (fill >= 0)
        hatch_fill(fe, fill, [&](QPainter *q) {
            q->drawEllipse(QPointF(cx + 0.5, cy + 0.5), r - 1, r - 1);
        });
}

static void pp_draw_text(drawing *dr, int x, int y, int fonttype, int fontsize,
                         int align, int colour, const char *text)
{
    frontend *fe = FE(dr);
    QPainter *p = fe->p;
    QFont f(fonttype == FONT_FIXED ? fe->mono : fe->sans);
    f.setPixelSize(fontsize > 0 ? fontsize : 1);
    QFontMetrics fm(f);
    QString s = QString::fromUtf8(text);
    int w = fm.horizontalAdvance(s);
    if (align & ALIGN_HCENTRE) x -= w / 2;
    else if (align & ALIGN_HRIGHT) x -= w;
    if (align & ALIGN_VCENTRE) {
        QRect b = fm.tightBoundingRect(s);
        y = y - b.top() - b.height() / 2;
    }
    p->setRenderHint(QPainter::Antialiasing, true);
    p->setRenderHint(QPainter::TextAntialiasing, true);
    p->setFont(f);
    p->setPen(col(fe, colour));
    p->drawText(x, y, s);
}

static void draw_info(frontend *fe);

static void pp_status_bar(drawing *dr, const char *text)
{
    frontend *fe = FE(dr);
    QString s = QString::fromUtf8(text);
    if (s != fe->statusText) {
        fe->statusText = s;
        fe->infoDirty = true;    /* drawn in flush(): a painter is active */
    }
}

static blitter *pp_blitter_new(drawing *dr, int w, int h)
{
    blitter *bl = new blitter;
    bl->w = w; bl->h = h;
    return bl;
}

static void pp_blitter_free(drawing *dr, blitter *bl) { delete bl; }

static void pp_blitter_save(drawing *dr, blitter *bl, int x, int y)
{
    frontend *fe = FE(dr);
    bl->img = fe->fb.copy(x + fe->area.x(), y + fe->area.y(), bl->w, bl->h);
}

static void pp_blitter_load(drawing *dr, blitter *bl, int x, int y)
{
    frontend *fe = FE(dr);
    if (bl->img.isNull()) return;
    fe->p->drawImage(x, y, bl->img);
}

static char *pp_text_fallback(drawing *dr, const char *const *strings, int n)
{
    return dupstr(strings[0]);
}

static const drawing_api pp_drawing = {
    1,
    pp_draw_text, pp_draw_rect, pp_draw_line, pp_draw_polygon,
    pp_draw_circle, pp_draw_update, pp_clip, pp_unclip,
    pp_start_draw, pp_end_draw, pp_status_bar,
    pp_blitter_new, pp_blitter_free, pp_blitter_save, pp_blitter_load,
    NULL, NULL, NULL, NULL, NULL, NULL,   /* printing */
    NULL, NULL,                           /* line_width, line_dotted */
    pp_text_fallback,
    pp_draw_thick_line,
};

/* ---------------------------------------------------------------------
 * Functions the midend needs from a front end.
 */
extern "C" {

void frontend_default_colour(frontend *fe, float *output)
{
    output[0] = output[1] = output[2] = 0.9F;
}

void get_random_seed(void **randseed, int *randseedsize)
{
    unsigned *s = snewn(4, unsigned);
    if (test_mode) {
        s[0] = test_seed; s[1] = s[2] = s[3] = 0;
    } else {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        s[0] = ts.tv_sec; s[1] = ts.tv_nsec; s[2] = getpid();
        FILE *f = fopen("/dev/urandom", "rb");
        if (f) { if (fread(&s[3], sizeof(unsigned), 1, f) != 1) s[3] = 0; fclose(f); }
    }
    *randseed = s;
    *randseedsize = 4 * sizeof(unsigned);
}

void activate_timer(frontend *fe)
{
    if (!fe->timerOn) { fe->timerOn = true; fe->lastTick = now(); }
}

void deactivate_timer(frontend *fe) { fe->timerOn = false; }

void fatal(const char *fmt, ...)
{
    va_list ap;
    fprintf(stderr, "puzzles: fatal error: ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
    exit(1);
}

}  /* extern "C" */

/* ---------------------------------------------------------------------
 * Saving and loading.
 */
static QString file_name(const game *g)
{
    QString n = QString::fromUtf8(g->name).toLower();
    n.replace(' ', '-');
    return n;
}

static void save_game(frontend *fe)
{
    if (fe->saveDir.isEmpty()) return;
    QDir().mkpath(fe->saveDir);
    QString path = fe->saveDir + "/" + file_name(fe->g) + ".sav";
    QString tmp = path + ".tmp";
    FILE *f = fopen(tmp.toLocal8Bit().constData(), "wb");
    if (!f) return;
    midend_serialise(fe->me, [](void *ctx, const void *buf, int len) {
        fwrite(buf, 1, len, (FILE *)ctx);
    }, f);
    fclose(f);
    rename(tmp.toLocal8Bit().constData(), path.toLocal8Bit().constData());
    QFile cur(fe->saveDir + "/current");
    if (cur.open(QIODevice::WriteOnly)) cur.write(fe->g->name);
}

static bool load_game(frontend *fe)
{
    if (fe->saveDir.isEmpty()) return false;
    QString path = fe->saveDir + "/" + file_name(fe->g) + ".sav";
    FILE *f = fopen(path.toLocal8Bit().constData(), "rb");
    if (!f) return false;
    const char *err = midend_deserialise(fe->me, [](void *ctx, void *buf, int len) {
        return fread(buf, 1, len, (FILE *)ctx) == (size_t)len;
    }, f);
    fclose(f);
    if (err) fprintf(stderr, "puzzles: %s: %s\n", path.toLocal8Bit().constData(), err);
    return err == nullptr;
}

/* ---------------------------------------------------------------------
 * Screen layout and the front end's own drawing.
 */
static void mark_full(frontend *fe, bool refresh)
{
    fe->full = true;
    if (refresh) fe->fullRefresh = true;
}

static void paint_button(QPainter &p, frontend *fe, const Button &b)
{
    p.setRenderHint(QPainter::Antialiasing, false);
    p.fillRect(b.r, b.on ? Qt::black : Qt::white);
    p.setPen(QPen(Qt::black, 3));
    p.setBrush(Qt::NoBrush);
    p.drawRect(b.r.adjusted(1, 1, -2, -2));
    QFont f(fe->sans);
    f.setPixelSize(b.fontPx);
    p.setFont(f);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    p.setPen(b.on ? Qt::white : (b.enabled ? Qt::black : QColor(170, 170, 170)));
    p.drawText(b.r, Qt::AlignCenter | Qt::TextWordWrap, b.label);
}

static const char *current_preset_title(frontend *fe)
{
    struct preset_menu *menu = midend_get_presets(fe->me, NULL);
    int id = midend_which_preset(fe->me);
    if (id < 0) return nullptr;
    std::function<const char *(struct preset_menu *)> find =
        [&](struct preset_menu *m) -> const char * {
        for (int i = 0; i < m->n_entries; i++) {
            if (m->entries[i].id == id) return m->entries[i].title;
            if (m->entries[i].submenu) {
                const char *t = find(m->entries[i].submenu);
                if (t) return t;
            }
        }
        return nullptr;
    };
    return find(menu);
}

static const GameInfo *info_for(const game *g)
{
    for (int i = 0; i < ngameinfo; i++)
        if (gameinfo[i].g == g) return &gameinfo[i];
    return nullptr;
}

/* The two lines under the toolbar: puzzle, type and state; objective. */
static void draw_info(frontend *fe)
{
    QRect r(0, TOOLBAR_H, W, INFO_H);
    QPainter p(&fe->fb);
    p.fillRect(r, Qt::white);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    p.setPen(Qt::black);

    QString title = QString::fromUtf8(fe->g->name);
    if (const char *a = alias_for(fe->g->name))
        if (strcmp(a, fe->g->name)) title += QString(" (%1)").arg(a);
    const char *pt = current_preset_title(fe);
    title += QString("  ·  ") + (pt ? QString::fromUtf8(pt) : QString("Custom"));

    QFont f(fe->sans);
    f.setPixelSize(44);
    f.setBold(true);
    p.setFont(f);
    p.drawText(QRect(MARGIN, r.y() + 8, W - 2 * MARGIN, 60),
               Qt::AlignLeft | Qt::AlignVCenter,
               QFontMetrics(f).elidedText(title, Qt::ElideRight, W - 2 * MARGIN - 220));

    int st = midend_status(fe->me);
    if (st != 0) {
        p.drawText(QRect(MARGIN, r.y() + 8, W - 2 * MARGIN, 60),
                   Qt::AlignRight | Qt::AlignVCenter, st > 0 ? "Solved" : "Lost");
    }

    /* Second line: the game's own status if it has one, else its aim. */
    const GameInfo *gi = info_for(fe->g);
    f.setBold(false);
    f.setPixelSize(34);
    p.setFont(f);
    QString line2 = fe->statusText;
    if (line2.isEmpty()) {
        line2 = QString::fromUtf8(gi ? gi->objective : "");
        p.setPen(QColor(68, 68, 68));
    }
    p.drawText(QRect(MARGIN, r.y() + 72, W - 2 * MARGIN, 56),
               Qt::AlignLeft | Qt::AlignVCenter,
               QFontMetrics(f).elidedText(line2, Qt::ElideRight, W - 2 * MARGIN));
    p.setPen(QPen(Qt::black, 2));
    p.drawLine(0, r.bottom(), W, r.bottom());
    p.end();
    add_dirty(fe, r);
}

static void do_new_game(frontend *fe);
static void open_games(frontend *fe);
static void open_types(frontend *fe, struct preset_menu *level);
static void relayout(frontend *fe);
static void redraw_all(frontend *fe, bool refresh);
static void after_move(frontend *fe);

static void process(frontend *fe, int x, int y, int button)
{
    midend_process_key(fe->me, x, y, button);
    midend_skip_animations(fe->me);
}

static void save_settings(frontend *fe)
{
    if (fe->saveDir.isEmpty()) return;
    QDir().mkpath(fe->saveDir);
    QFile f(fe->saveDir + "/settings");
    if (f.open(QIODevice::WriteOnly))
        f.write(QString("colour %1\nsymbols %2\n").arg(fe->colour).arg(fe->symbols).toUtf8());
}

static void load_settings(frontend *fe)
{
    if (fe->saveDir.isEmpty()) return;
    QFile f(fe->saveDir + "/settings");
    if (!f.open(QIODevice::ReadOnly)) return;
    for (const QString &line : QString::fromUtf8(f.readAll()).split('\n')) {
        QStringList kv = line.split(' ', Qt::SkipEmptyParts);
        if (kv.size() != 2) continue;
        if (kv[0] == "colour") fe->colour = kv[1].toInt() != 0;
        if (kv[0] == "symbols") fe->symbols = kv[1].toInt() != 0;
    }
}

static void set_colour_options(frontend *fe, bool colour, bool symbols)
{
    fe->colour = colour;
    fe->symbols = symbols;
    save_settings(fe);
    make_colours(fe);
    redraw_all(fe, true);
}

static void build_game_buttons(frontend *fe)
{
    fe->buttons.clear();
    struct { const char *label; std::function<void()> act; } tb[] = {
        {"Puzzles", [fe] { open_games(fe); }},
        {"Type", [fe] { open_types(fe, midend_get_presets(fe->me, NULL)); }},
        {"New", [fe] { do_new_game(fe); }},
        {"Restart", [fe] { midend_restart_game(fe->me); midend_skip_animations(fe->me); after_move(fe); }},
        {"Undo", [fe] { process(fe, -1, -1, UI_UNDO); after_move(fe); }},
        {"Redo", [fe] { process(fe, -1, -1, UI_REDO); after_move(fe); }},
        {"Solve", [fe] {
            const char *err = midend_solve(fe->me);
            midend_skip_animations(fe->me);
            if (err) fe->statusText = QString::fromUtf8(err);
            after_move(fe);
        }},
    };
    int n = sizeof(tb) / sizeof(tb[0]);
    for (int i = 0; i < n; i++) {
        Button b;
        b.r = QRect(i * W / n, 0, (i + 1) * W / n - i * W / n, TOOLBAR_H);
        b.label = tb[i].label;
        b.act = tb[i].act;
        if (b.label == "Undo") b.enabled = midend_can_undo(fe->me);
        if (b.label == "Redo") b.enabled = midend_can_redo(fe->me);
        if (b.label == "Solve") b.enabled = fe->g->can_solve;
        fe->buttons.push_back(b);
    }

    /* The keypad the puzzle asks for, in rows of at most 10. */
    int rows = (fe->nkeys + 9) / 10;
    int top = H - MODE_H - rows * KEY_H;
    for (int i = 0; i < fe->nkeys; i++) {
        int row = i / 10;
        int inrow = std::min(10, fe->nkeys - row * 10);
        int col = i - row * 10;
        Button b;
        b.r = QRect(col * W / inrow, top + row * KEY_H,
                    (col + 1) * W / inrow - col * W / inrow, KEY_H);
        QString l = QString::fromUtf8(fe->keys[i].label);
        b.label = l;
        b.fontPx = l.length() > 2 ? 40 : 60;
        int button = fe->keys[i].button;
        b.act = [fe, button] { process(fe, -1, -1, button); after_move(fe); };
        fe->buttons.push_back(b);
    }

    /* The bottom row: what a tap means, colour, symbols, a refresh. */
    Button l, r, colour, sym, ref;
    l.r = QRect(0, H - MODE_H, W / 4, MODE_H);
    l.label = "Tap = left click";
    l.on = !fe->rightMode;
    l.act = [fe] { fe->rightMode = false; build_game_buttons(fe); redraw_all(fe, false); };
    r.r = QRect(W / 4, H - MODE_H, W / 4, MODE_H);
    r.label = "Tap = right click";
    r.on = fe->rightMode;
    r.act = [fe] { fe->rightMode = true; build_game_buttons(fe); redraw_all(fe, false); };
    colour.r = QRect(W / 2, H - MODE_H, W / 6, MODE_H);
    colour.label = "Colour";
    colour.on = fe->colour;
    colour.act = [fe] { set_colour_options(fe, !fe->colour, fe->symbols); };
    sym.r = QRect(W * 4 / 6, H - MODE_H, W / 6, MODE_H);
    sym.label = "Symbols";
    sym.on = fe->symbols;
    sym.act = [fe] { set_colour_options(fe, fe->colour, !fe->symbols); };
    ref.r = QRect(W * 5 / 6, H - MODE_H, W - W * 5 / 6, MODE_H);
    ref.label = "Refresh";
    ref.act = [fe] { redraw_all(fe, true); };
    l.fontPx = r.fontPx = 36;
    colour.fontPx = sym.fontPx = ref.fontPx = 38;
    fe->buttons.push_back(l);
    fe->buttons.push_back(r);
    fe->buttons.push_back(colour);
    fe->buttons.push_back(sym);
    fe->buttons.push_back(ref);
}

static int keypad_height(frontend *fe)
{
    return ((fe->nkeys + 9) / 10) * KEY_H;
}

static void relayout(frontend *fe)
{
    if (fe->keys) free_keys(fe->keys, fe->nkeys);
    fe->keys = midend_request_keys(fe->me, &fe->nkeys);
    int top = TOOLBAR_H + INFO_H + MARGIN;
    int bottom = H - MODE_H - keypad_height(fe) - MARGIN;
    int w = W - 2 * MARGIN, h = bottom - top;
    midend_size(fe->me, &w, &h, true, 1.0);
    fe->area = QRect((W - w) / 2, top + (bottom - top - h) / 2, w, h);
}

static void redraw_all(frontend *fe, bool refresh)
{
    if (fe->screen != GAME) return;
    build_game_buttons(fe);
    {
        QPainter p(&fe->fb);
        p.fillRect(0, 0, W, H, Qt::white);
        for (auto &b : fe->buttons) paint_button(p, fe, b);
    }
    draw_info(fe);
    midend_force_redraw(fe->me);
    mark_full(fe, refresh);
}

/* After anything that may change the game: buttons, state line, save. */
static void after_move(frontend *fe)
{
    bool undo = midend_can_undo(fe->me), redo = midend_can_redo(fe->me);
    for (auto &b : fe->buttons) {
        bool want = b.enabled;
        if (b.label == "Undo") want = undo;
        if (b.label == "Redo") want = redo;
        if (want != b.enabled) {
            b.enabled = want;
            QPainter p(&fe->fb);
            paint_button(p, fe, b);
            add_dirty(fe, b.r);
        }
    }
    int st = midend_status(fe->me);
    if (st != fe->lastStatus) { fe->lastStatus = st; draw_info(fe); }
    save_game(fe);
}

static void start_game(frontend *fe, const game *g, bool load)
{
    if (fe->me) {
        save_game(fe);
        midend_free(fe->me);
    }
    if (fe->keys) { free_keys(fe->keys, fe->nkeys); fe->keys = nullptr; fe->nkeys = 0; }
    fe->g = g;
    fe->me = midend_new(fe, g, &pp_drawing, fe);
    fe->statusText.clear();
    if (!(load && load_game(fe)))
        midend_new_game(fe->me);
    make_colours(fe);
    fe->screen = GAME;
    relayout(fe);
    fe->lastStatus = midend_status(fe->me);
    redraw_all(fe, true);
    midend_skip_animations(fe->me);
    save_game(fe);
}

static void do_new_game(frontend *fe)
{
    fe->statusText.clear();
    midend_new_game(fe->me);
    relayout(fe);
    fe->lastStatus = midend_status(fe->me);
    redraw_all(fe, true);
    midend_skip_animations(fe->me);
    save_game(fe);
}

/* ---------------------------------------------------------------------
 * Menus: the puzzle picker and the type (preset) list.
 */
static void paint_menu(frontend *fe, const QString &title)
{
    QPainter p(&fe->fb);
    p.fillRect(0, 0, W, H, Qt::white);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    QFont f(fe->sans);
    f.setPixelSize(56);
    f.setBold(true);
    p.setFont(f);
    p.setPen(Qt::black);
    p.drawText(QRect(MARGIN, 0, W - 2 * MARGIN, TOOLBAR_H),
               Qt::AlignLeft | Qt::AlignVCenter, title);
    for (auto &b : fe->buttons) paint_button(p, fe, b);
    p.end();
    mark_full(fe, true);
}

static void close_menu(frontend *fe)
{
    fe->screen = GAME;
    redraw_all(fe, true);
}

static void open_games(frontend *fe)
{
    fe->screen = MENU_GAMES;
    fe->buttons.clear();
    Button close;
    close.r = QRect(W - 300, 0, 300, TOOLBAR_H);
    close.label = "Close";
    close.act = [fe] { close_menu(fe); };
    fe->buttons.push_back(close);
    /* Quit: save and exit; AppLoad closes the window when we exit. */
    Button quit;
    quit.r = QRect(W - 600, 0, 280, TOOLBAR_H);
    quit.label = "Quit";
    quit.act = [fe] { fe->quit = true; };
    fe->buttons.push_back(quit);

    std::vector<int> order;
    for (int i = 0; i < ngameinfo; i++) order.push_back(i);
    std::sort(order.begin(), order.end(), [](int a, int b) {
        return QString::fromUtf8(gameinfo[a].g->name).compare(
            QString::fromUtf8(gameinfo[b].g->name), Qt::CaseInsensitive) < 0;
    });
    int cols = 3, n = order.size();
    int rows = (n + cols - 1) / cols;
    int top = TOOLBAR_H + 10, rowh = (H - top - MARGIN) / rows;
    if (rowh > 150) rowh = 150;
    for (int k = 0; k < n; k++) {
        const game *g = gameinfo[order[k]].g;
        int c = k / rows, r = k % rows;     /* fill columns top to bottom */
        Button b;
        b.r = QRect(MARGIN + c * (W - 2 * MARGIN) / cols, top + r * rowh,
                    (W - 2 * MARGIN) / cols - 12, rowh - 10);
        QString l = QString::fromUtf8(g->name);
        if (const char *a = alias_for(g->name))
            if (strcmp(a, g->name)) l += QString("\n") + a;
        b.label = l;
        b.fontPx = 36;
        b.on = (g == fe->g);
        b.act = [fe, g] { start_game(fe, g, true); };
        fe->buttons.push_back(b);
    }
    paint_menu(fe, "Puzzles");
}

static void open_types(frontend *fe, struct preset_menu *level)
{
    fe->screen = MENU_TYPE;
    fe->menuLevel = level;
    fe->buttons.clear();
    Button close;
    close.r = QRect(W - 300, 0, 300, TOOLBAR_H);
    close.label = "Close";
    close.act = [fe] { close_menu(fe); };
    fe->buttons.push_back(close);
    struct preset_menu *topm = midend_get_presets(fe->me, NULL);
    if (level != topm) {
        Button back;
        back.r = QRect(W - 600, 0, 280, TOOLBAR_H);
        back.label = "Back";
        back.act = [fe, topm] { open_types(fe, topm); };
        fe->buttons.push_back(back);
    }
    int cur = midend_which_preset(fe->me);
    int n = level->n_entries;
    int cols = n > 12 ? 2 : 1;
    int rows = (n + cols - 1) / cols;
    int top = TOOLBAR_H + 10, rowh = (H - top - MARGIN) / std::max(rows, 1);
    if (rowh > 140) rowh = 140;
    for (int k = 0; k < n; k++) {
        struct preset_menu_entry *e = &level->entries[k];
        int c = k / rows, r = k % rows;
        Button b;
        b.r = QRect(MARGIN + c * (W - 2 * MARGIN) / cols, top + r * rowh,
                    (W - 2 * MARGIN) / cols - 12, rowh - 10);
        b.label = QString::fromUtf8(e->title) + (e->submenu ? "  ›" : "");
        b.fontPx = 40;
        b.on = (e->id == cur);
        if (e->submenu) {
            struct preset_menu *sub = e->submenu;
            b.act = [fe, sub] { open_types(fe, sub); };
        } else {
            game_params *params = e->params;
            b.act = [fe, params] {
                midend_set_params(fe->me, params);
                fe->screen = GAME;
                do_new_game(fe);
            };
        }
        fe->buttons.push_back(b);
    }
    paint_menu(fe, QString("Type of ") + QString::fromUtf8(fe->g->name));
}

/* ---------------------------------------------------------------------
 * Input: taps, long presses and drags, from the pen or a finger.
 */
static int button_at(frontend *fe, QPoint pt)
{
    for (int i = 0; i < (int)fe->buttons.size(); i++)
        if (fe->buttons[i].r.contains(pt)) return i;
    return -1;
}

static void puzzle_event(frontend *fe, QPoint pt, int button)
{
    process(fe, pt.x() - fe->area.x(), pt.y() - fe->area.y(), button);
}

static void on_press(frontend *fe, QPoint pt, int dev, bool pen)
{
    if (fe->gs != frontend::NONE) {
        /* A pen beats a resting palm: drop an undecided touch. */
        if (pen && !fe->gpen && fe->gs == frontend::PENDING) fe->gs = frontend::NONE;
        else return;
    }
    if (!pen && now() - fe->lastPen < 1.0) return;   /* palm while writing */
    fe->gdev = dev; fe->gpen = pen;
    fe->gstart = fe->glast = pt;
    fe->gt0 = now();
    fe->gmoved = false;
    int b = button_at(fe, pt);
    if (b >= 0 || fe->screen != GAME) {
        fe->gs = frontend::BUTTON;
        fe->gbutton = b;
        return;
    }
    if (fe->rightMode) {
        fe->gs = frontend::RIGHT;
        puzzle_event(fe, pt, RIGHT_BUTTON);
    } else {
        fe->gs = frontend::PENDING;
    }
}

static void on_move(frontend *fe, QPoint pt, int dev)
{
    if (fe->gs == frontend::NONE || dev != fe->gdev) return;
    fe->glast = pt;
    fe->gmoved = true;
}

/* Called once per batch of input, so a fast drag makes one redraw. */
static void flush_move(frontend *fe)
{
    if (!fe->gmoved) return;
    fe->gmoved = false;
    QPoint pt = fe->glast;
    if (fe->gs == frontend::PENDING) {
        if ((pt - fe->gstart).manhattanLength() < MOVE_SLOP) return;
        fe->gs = frontend::LEFT;
        puzzle_event(fe, fe->gstart, LEFT_BUTTON);
        puzzle_event(fe, pt, LEFT_DRAG);
    } else if (fe->gs == frontend::LEFT) {
        puzzle_event(fe, pt, LEFT_DRAG);
    } else if (fe->gs == frontend::RIGHT) {
        puzzle_event(fe, pt, RIGHT_DRAG);
    }
}

static void on_release(frontend *fe, QPoint pt, int dev)
{
    if (fe->gs == frontend::NONE || dev != fe->gdev) return;
    flush_move(fe);
    if (fe->gpen) fe->lastPen = now();
    int gs = fe->gs;
    fe->gs = frontend::NONE;
    switch (gs) {
      case frontend::BUTTON: {
        int b = button_at(fe, pt);
        if (b >= 0 && b == fe->gbutton && fe->buttons[b].enabled) {
            auto act = fe->buttons[b].act;   /* may rebuild the buttons */
            act();
        }
        return;
      }
      case frontend::PENDING:
        puzzle_event(fe, fe->gstart, LEFT_BUTTON);
        puzzle_event(fe, fe->gstart, LEFT_RELEASE);
        break;
      case frontend::LEFT:
        puzzle_event(fe, pt, LEFT_RELEASE);
        break;
      case frontend::RIGHT:
        puzzle_event(fe, pt, RIGHT_RELEASE);
        break;
    }
    after_move(fe);
}

/* Long presses and the game clock. */
static void tick(frontend *fe)
{
    if (fe->gs == frontend::PENDING && now() - fe->gt0 >= LONG_PRESS) {
        fe->gs = frontend::RIGHT;
        puzzle_event(fe, fe->gstart, RIGHT_BUTTON);
    }
    if (fe->timerOn && fe->me) {
        double t = now();
        float dt = (float)(t - fe->lastTick);
        if (dt >= 0.25f) {
            fe->lastTick = t;
            midend_timer(fe->me, dt);
            midend_skip_animations(fe->me);
        }
    }
}

static int poll_timeout(frontend *fe)
{
    int t = -1;
    if (fe->gs == frontend::PENDING) {
        int ms = (int)((fe->gt0 + LONG_PRESS - now()) * 1000) + 1;
        t = ms < 0 ? 0 : ms;
    }
    if (fe->timerOn && (t < 0 || t > 250)) t = 250;
    return t;
}

/* Send what changed to the screen. */
static void flush(frontend *fe)
{
    if (fe->infoDirty && fe->screen == GAME && !fe->p) draw_info(fe);
    fe->infoDirty = false;
    if (fe->full) {
        if (fe->conn) {
            fe->conn->updateAll();
            if (fe->fullRefresh) fe->conn->fullRefresh();
        }
        fe->updateLog.push_back(QRect(0, 0, W, H));
    } else {
        for (const QRect &r : fe->dirty) {
            if (fe->conn) fe->conn->updatePartial(r.x(), r.y(), r.width(), r.height());
            fe->updateLog.push_back(r);
        }
    }
    fe->full = fe->fullRefresh = false;
    fe->dirty.clear();
}

/* ---------------------------------------------------------------------
 * Start-up.
 */
static QString exe_dir()
{
    if (const char *d = getenv("PUZZLES_DIR")) return QString::fromUtf8(d);
    return QFileInfo(QFile::symLinkTarget("/proc/self/exe")).absolutePath();
}

static void load_fonts(frontend *fe)
{
    QString d = exe_dir() + "/fonts/";
    auto add = [](const QString &path) {
        int id = QFontDatabase::addApplicationFont(path);
        if (id < 0) return QString();
        QStringList fam = QFontDatabase::applicationFontFamilies(id);
        return fam.isEmpty() ? QString() : fam[0];
    };
    fe->sans = add(d + "DejaVuSans.ttf");
    add(d + "DejaVuSans-Bold.ttf");
    fe->mono = add(d + "DejaVuSansMono.ttf");
    if (fe->sans.isEmpty()) fe->sans = "Noto Sans";
    if (fe->mono.isEmpty()) fe->mono = fe->sans;
}

static const game *find_game(const QString &name)
{
    for (int i = 0; i < gamecount; i++)
        if (name.compare(QString::fromUtf8(gamelist[i]->name), Qt::CaseInsensitive) == 0 ||
            name.compare(file_name(gamelist[i]), Qt::CaseInsensitive) == 0)
            return gamelist[i];
    return nullptr;
}

static const game *first_game(frontend *fe)
{
    if (!fe->saveDir.isEmpty()) {
        QFile cur(fe->saveDir + "/current");
        if (cur.open(QIODevice::ReadOnly))
            if (const game *g = find_game(QString::fromUtf8(cur.readAll()).trimmed()))
                return g;
    }
    const game *g = find_game("Solo");
    return g ? g : gamelist[0];
}

/*
 * Test mode. Commands, one per line:
 *   game NAME          switch puzzle (a fresh game; no saved state)
 *   seed N             random seed for the next new game
 *   id GAMEID          load a game by its ID (e.g. "9x9:...")
 *   new | restart | undo | redo | solve
 *   tap X Y            finger tap at screen coordinates
 *   pen X Y            pen tap
 *   long X Y           long press (right click)
 *   drag X1 Y1 X2 Y2   finger drag in 8 steps
 *   key N              press the Nth on-screen key (0-based)
 *   preset N           choose the Nth top-level preset
 *   shot FILE          write the screen to OUT/FILE
 *   print              print the game as text, if it can
 *   status             print the state line and the last updates
 *   colour 0|1         grey or colour mode
 *   symbols 0|1        hatch patterns on coloured fills
 *   palette            print the puzzle's colours as drawn, and slots
 */
static int run_script(frontend *fe, const QString &script, const QString &out)
{
    QFile f(script);
    if (!f.open(QIODevice::ReadOnly)) { fprintf(stderr, "cannot read %s\n", qPrintable(script)); return 1; }
    QDir().mkpath(out);
    QTextStream in(&f);
    auto step = [&]() { flush_move(fe); tick(fe); flush(fe); };
    while (!in.atEnd()) {
        QString line = in.readLine().trimmed();
        if (line.isEmpty() || line.startsWith('#')) continue;
        QStringList a = line.split(' ', Qt::SkipEmptyParts);
        QString c = a[0];
        auto I = [&](int i) { return a.value(i).toInt(); };
        fe->updateLog.clear();
        if (c == "game") {
            const game *g = find_game(a.mid(1).join(' '));
            if (!g) { fprintf(stderr, "no game %s\n", qPrintable(line)); return 1; }
            start_game(fe, g, false);
        } else if (c == "seed") {
            test_seed = I(1);
        } else if (c == "id") {
            const char *err = midend_game_id(fe->me, qPrintable(a.value(1)));
            if (err) { fprintf(stderr, "id: %s\n", err); return 1; }
            midend_new_game(fe->me);
            relayout(fe);
            redraw_all(fe, true);
            midend_skip_animations(fe->me);
        } else if (c == "new" || c == "restart" || c == "undo" ||
                   c == "redo" || c == "solve") {
            QString label = c == "new" ? "New" : c == "restart" ? "Restart" :
                c == "undo" ? "Undo" : c == "redo" ? "Redo" : "Solve";
            for (auto &b : fe->buttons)
                if (b.label == label) { auto act = b.act; act(); break; }
        } else if (c == "tap" || c == "pen") {
            bool pen = c == "pen";
            on_press(fe, QPoint(I(1), I(2)), 0, pen);
            test_clock += 0.1; step();
            on_release(fe, QPoint(I(1), I(2)), 0);
            if (pen) test_clock += 1.1;
        } else if (c == "long") {
            on_press(fe, QPoint(I(1), I(2)), 0, false);
            test_clock += 0.6; step();
            on_release(fe, QPoint(I(1), I(2)), 0);
        } else if (c == "drag") {
            QPoint p0(I(1), I(2)), p1(I(3), I(4));
            on_press(fe, p0, 0, false);
            for (int i = 1; i <= 8; i++) {
                test_clock += 0.03;
                on_move(fe, p0 + (p1 - p0) * i / 8, 0);
                step();
            }
            on_release(fe, p1, 0);
        } else if (c == "key") {
            int k = I(1);
            if (k < 0 || k >= fe->nkeys) { fprintf(stderr, "no key %d\n", k); return 1; }
            process(fe, -1, -1, fe->keys[k].button);
            after_move(fe);
        } else if (c == "preset") {
            struct preset_menu *m = midend_get_presets(fe->me, NULL);
            int k = I(1);
            if (k < 0 || k >= m->n_entries || !m->entries[k].params) { fprintf(stderr, "no preset %d\n", k); return 1; }
            midend_set_params(fe->me, m->entries[k].params);
            do_new_game(fe);
        } else if (c == "colour" || c == "symbols") {
            bool on = I(1) != 0;
            set_colour_options(fe, c == "colour" ? on : fe->colour,
                               c == "symbols" ? on : fe->symbols);
        } else if (c == "palette") {
            for (size_t i = 0; i < fe->cols.size(); i++)
                printf("palette %s %zu: %s slot %d\n", fe->g->name, i,
                       qPrintable(fe->cols[i].name()), fe->cslot[i]);
            continue;
        } else if (c == "shot") {
            flush(fe);
            fe->fb.save(out + "/" + a.value(1));
            continue;
        } else if (c == "print") {
            if (midend_can_format_as_text_now(fe->me)) {
                char *t = midend_text_format(fe->me);
                printf("%s\n", t);
                sfree(t);
            }
            continue;
        } else if (c == "status") {
            printf("status: %d  %s  %s\n", midend_status(fe->me),
                   qPrintable(fe->statusText), fe->rightMode ? "(right mode)" : "");
            continue;
        } else {
            fprintf(stderr, "unknown command: %s\n", qPrintable(line));
            return 1;
        }
        step();
        if (fe->quit) {
            printf("%-28s quit\n", qPrintable(line.left(28)));
            if (fe->me) save_game(fe);
            return 0;
        }
        for (auto &r : fe->updateLog)
            printf("%-28s update %d,%d %dx%d\n", qPrintable(line.left(28)),
                   r.x(), r.y(), r.width(), r.height());
    }
    return 0;
}

int main(int argc, char **argv)
{
    QString script, out = ".";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--script") && i + 1 < argc) script = argv[++i];
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) out = argv[++i];
    }
    test_mode = !script.isEmpty();
    bool debug = getenv("PUZZLES_DEBUG") != nullptr;

    /* Fonts and QPainter need a QGuiApplication, but never a window. */
    qputenv("QT_QPA_PLATFORM", "offscreen");
    int qargc = 1;
    QGuiApplication app(qargc, argv);

    static frontend fe0;
    frontend *fe = &fe0;
    load_fonts(fe);

    if (test_mode) {
        fe->fb = QImage(W, H, QImage::Format_RGB888);
        fe->fb.fill(Qt::white);
        start_game(fe, first_game(fe), false);
        return run_script(fe, script, out);
    }

    const char *key = getenv("QTFB_KEY");
    if (!key) {
        fprintf(stderr, "puzzles: QTFB_KEY is not set: start me from AppLoad, "
                "or use --script FILE --out DIR to test.\n");
        return 2;
    }
    static qtfb::Connection conn;
    if (!conn.open(atoi(key), W, H)) return 3;
    fe->conn = &conn;
    fe->fb = QImage(conn.shm, W, H, W * 3, QImage::Format_RGB888);
    fe->fb.fill(Qt::white);

    const char *sd = getenv("PUZZLES_SAVE_DIR");
    if (sd) fe->saveDir = QString::fromUtf8(sd);
    else fe->saveDir = QDir::homePath() + "/.local/share/sgt-puzzles";
    load_settings(fe);

    start_game(fe, first_game(fe), true);
    flush(fe);

    for (;;) {
        struct pollfd pfd = { conn.fd, POLLIN, 0 };
        ::poll(&pfd, 1, poll_timeout(fe));
        qtfb::ServerMessage m;
        int r;
        while ((r = conn.poll(m)) > 0) {
            if (m.type != qtfb::MSG_USERINPUT) continue;
            const qtfb::UserInput &u = m.input;
            QPoint pt(u.x, u.y);
            if (debug)
                fprintf(stderr, "input %#x dev %d at %d,%d (state %d)\n",
                        u.inputType, u.devId, u.x, u.y, (int)fe->gs);
            switch (u.inputType) {
              case qtfb::TOUCH_PRESS: on_press(fe, pt, u.devId, false); break;
              case qtfb::TOUCH_UPDATE: on_move(fe, pt, u.devId); break;
              case qtfb::TOUCH_RELEASE: on_release(fe, pt, u.devId); break;
              case qtfb::PEN_PRESS: fe->lastPen = now(); on_press(fe, pt, -100, true); break;
              case qtfb::PEN_UPDATE: fe->lastPen = now(); on_move(fe, pt, -100); break;
              case qtfb::PEN_RELEASE: on_release(fe, pt, -100); break;
            }
        }
        if (r < 0) break;                  /* AppLoad closed us */
        if (fe->quit) break;               /* the Quit button */
        flush_move(fe);
        tick(fe);
        flush(fe);
    }
    if (fe->me) save_game(fe);
    if (fe->quit) conn.close();            /* tell AppLoad, then exit */
    return 0;
}
