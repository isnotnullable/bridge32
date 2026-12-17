/*
 * FreeType: a TrueType font (DejaVu Sans, given with rc_input) rendered
 * at several sizes with the bytecode hinter, the light auto-hinter and no
 * hinting, in grey and monochrome, plus outlines, kerning, transforms and
 * emboldening.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "rc.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include FT_GLYPH_H
#include FT_SYNTHESIS_H

static unsigned char *font;
static int font_size;

RC_EXPORT void RC_CALL rc_input(const void *data, int size)
{
    free(font);
    font = (unsigned char *)malloc((size_t)size);
    memcpy(font, data, (size_t)size);
    font_size = size;
}

static rc_u64 bitmap_hash(rc_u64 h, const FT_Bitmap *b)
{
    unsigned y;
    int pitch = b->pitch < 0 ? -b->pitch : b->pitch;
    unsigned bytes = b->pixel_mode == FT_PIXEL_MODE_MONO ? (b->width + 7) / 8 : b->width;
    for (y = 0; y < b->rows; y++) h = rc_hash_more(h, b->buffer + (size_t)y * pitch, bytes);
    return h;
}

/* outline decomposition: counts and a hash of the points it reports */
typedef struct { rc_u64 h; int moves, lines, conics, cubics; } walk;
static int w_move(const FT_Vector *to, void *u) { walk *w = (walk *)u; w->moves++; w->h = rc_hash_more(w->h, to, sizeof *to); return 0; }
static int w_line(const FT_Vector *to, void *u) { walk *w = (walk *)u; w->lines++; w->h = rc_hash_more(w->h, to, sizeof *to); return 0; }
static int w_conic(const FT_Vector *c, const FT_Vector *to, void *u)
{ walk *w = (walk *)u; w->conics++; w->h = rc_hash_more(w->h, c, sizeof *c); w->h = rc_hash_more(w->h, to, sizeof *to); return 0; }
static int w_cubic(const FT_Vector *c1, const FT_Vector *c2, const FT_Vector *to, void *u)
{ walk *w = (walk *)u; w->cubics++; w->h = rc_hash_more(w->h, c1, sizeof *c1); w->h = rc_hash_more(w->h, c2, sizeof *c2); w->h = rc_hash_more(w->h, to, sizeof *to); return 0; }

static const char text[] = "The quick brown fox jumps over the lazy dog 0123456789 AVAWTo &@%$#";

int RC_CALL rc_test(char *out, int cap)
{
    static const struct { int px; FT_Int32 flags; const char *name; } modes[] = {
        { 9, FT_LOAD_DEFAULT, "hinted 9" },
        { 13, FT_LOAD_DEFAULT, "hinted 13" },
        { 24, FT_LOAD_DEFAULT, "hinted 24" },
        { 13, FT_LOAD_TARGET_LIGHT, "light 13" },
        { 17, FT_LOAD_TARGET_LIGHT | FT_LOAD_FORCE_AUTOHINT, "autohint 17" },
        { 32, FT_LOAD_NO_HINTING, "unhinted 32" },
        { 15, FT_LOAD_TARGET_MONO, "mono 15" },
        { 20, FT_LOAD_TARGET_LCD, "lcd 20" },
    };
    FT_Library lib;
    FT_Face face;
    FT_Int ma, mi, pa;
    size_t m, i;
    RC_BEGIN(out, cap);
    if (!font) { rc_printf(o, "no font given (rc_input)\n"); RC_END(); }
    if (FT_Init_FreeType(&lib)) { rc_printf(o, "FT_Init_FreeType failed\n"); RC_END(); }
    FT_Library_Version(lib, &ma, &mi, &pa);
    rc_printf(o, "FreeType %d.%d.%d\n", ma, mi, pa);
    if (FT_New_Memory_Face(lib, font, font_size, 0, &face)) { rc_printf(o, "cannot open the font\n"); FT_Done_FreeType(lib); RC_END(); }
    rc_printf(o, "%s %s, %ld glyphs, %d units/em, asc %d desc %d, kerning %d\n", face->family_name, face->style_name,
              face->num_glyphs, face->units_per_EM, face->ascender, face->descender, FT_HAS_KERNING(face) ? 1 : 0);
    for (m = 0; m < sizeof modes / sizeof modes[0]; m++) {
        rc_u64 h = 0xcbf29ce484222325ull;
        long adv = 0, kern = 0;
        FT_UInt prev = 0;
        FT_Render_Mode rm = FT_LOAD_TARGET_MODE(modes[m].flags);
        FT_Set_Pixel_Sizes(face, 0, (FT_UInt)modes[m].px);
        for (i = 0; text[i]; i++) {
            FT_UInt gi = FT_Get_Char_Index(face, (unsigned char)text[i]);
            if (prev && gi) {
                FT_Vector k;
                FT_Get_Kerning(face, prev, gi, FT_KERNING_DEFAULT, &k);
                kern += k.x;
            }
            prev = gi;
            if (FT_Load_Glyph(face, gi, modes[m].flags)) { rc_printf(o, "load %u failed\n", gi); continue; }
            if (FT_Render_Glyph(face->glyph, rm)) { rc_printf(o, "render %u failed\n", gi); continue; }
            adv += face->glyph->advance.x;
            h = rc_hash_more(h, &face->glyph->bitmap_left, sizeof(FT_Int));
            h = rc_hash_more(h, &face->glyph->bitmap_top, sizeof(FT_Int));
            h = bitmap_hash(h, &face->glyph->bitmap);
        }
        rc_printf(o, "%-12s advance %ld kerning %ld bitmaps " RC_HASH_FMT "\n", modes[m].name, adv, kern, RC_HASH_ARG(h));
    }
    {
        /* outlines, at 1000 units, unhinted: decomposition, bbox, transforms, emboldening */
        static const char glyphs[] = "@&gQ8%";
        FT_Outline_Funcs f = { w_move, w_line, w_conic, w_cubic, 0, 0 };
        FT_Set_Char_Size(face, 0, 1000 * 64, 72, 72);
        for (i = 0; glyphs[i]; i++) {
            walk w;
            FT_BBox bb;
            FT_Matrix mx = { 0x10000, 0x5000, 0, 0x10000 };
            FT_Glyph g;
            memset(&w, 0, sizeof w);
            w.h = 0xcbf29ce484222325ull;
            FT_Load_Char(face, (unsigned char)glyphs[i], FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP);
            FT_Outline_Decompose(&face->glyph->outline, &f, &w);
            FT_Outline_Get_CBox(&face->glyph->outline, &bb);
            rc_printf(o, "'%c': %d contours %d points, moves %d lines %d conics %d cubics %d " RC_HASH_FMT " box %ld %ld %ld %ld",
                      glyphs[i], face->glyph->outline.n_contours, face->glyph->outline.n_points, w.moves, w.lines, w.conics, w.cubics,
                      RC_HASH_ARG(w.h), bb.xMin, bb.yMin, bb.xMax, bb.yMax);
            FT_Outline_Transform(&face->glyph->outline, &mx);
            FT_Outline_Embolden(&face->glyph->outline, 40);
            FT_Outline_Get_BBox(&face->glyph->outline, &bb);
            rc_printf(o, "  slanted bold box %ld %ld %ld %ld", bb.xMin, bb.yMin, bb.xMax, bb.yMax);
            if (!FT_Get_Glyph(face->glyph, &g)) {
                FT_Vector origin = { 0, 0 };
                FT_Matrix rot = { 0xB505, -0xB505, 0xB505, 0xB505 };   /* 45 degrees */
                FT_Glyph_Transform(g, &rot, &origin);
                if (!FT_Glyph_To_Bitmap(&g, FT_RENDER_MODE_NORMAL, NULL, 1)) {
                    FT_BitmapGlyph bg = (FT_BitmapGlyph)g;
                    rc_printf(o, "  rotated %ux%u " RC_HASH_FMT, bg->bitmap.width, bg->bitmap.rows, RC_HASH_ARG(bitmap_hash(0, &bg->bitmap)));
                }
                FT_Done_Glyph(g);
            }
            rc_printf(o, "\n");
        }
    }
    rc_printf(o, "bad font: error %d\n", FT_New_Memory_Face(lib, font + 100, 5000, 0, &face) ? 1 : 0);
    FT_Done_FreeType(lib);
    RC_END();
}

int RC_CALL rc_bench_count(void) { return 1; }
const char *RC_CALL rc_bench_name(int i) { (void)i; return "FreeType (render, 5 sizes)"; }

unsigned RC_CALL rc_bench(int i, int quick)
{
    FT_Library lib;
    FT_Face face;
    rc_u64 h = 0xcbf29ce484222325ull;
    int px, rounds = quick ? 1 : 6, r;
    FT_UInt gi;
    (void)i;
    if (!font || FT_Init_FreeType(&lib)) return 0;
    if (FT_New_Memory_Face(lib, font, font_size, 0, &face)) { FT_Done_FreeType(lib); return 0; }
    for (r = 0; r < rounds; r++)
        for (px = 10; px <= 42; px += 8) {
            FT_Set_Pixel_Sizes(face, 0, (FT_UInt)px);
            for (gi = 1; gi < 600; gi += 1 + (unsigned)r) {
                if (FT_Load_Glyph(face, gi, FT_LOAD_RENDER)) continue;
                h = bitmap_hash(h, &face->glyph->bitmap);
            }
        }
    FT_Done_Face(face);
    FT_Done_FreeType(lib);
    return (unsigned)h;
}
