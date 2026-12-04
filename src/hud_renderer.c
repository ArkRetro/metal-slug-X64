/* Fix-layer HUD on the N64 (docs/ARMAS_VEHICULOS.md §11): the map of
 * neo_hud.c drawn from the S-ROM tiles (rom:/fixed.bin, 8x8 4bpp) with the
 * fix palettes (rom:/hud-palette.bin, RGBA5551, pen 0 clear) above every
 * layer. Fix column c, row r is Neo Geo pixel (8c, 8r); raster rows 16..239
 * are the screen rows 8..231 of the 304x224 window (columns 1..38, rows
 * 2..29). Cheap: a cell is rasterised into a CI8 strip (palette << 4 | pen,
 * the 256 fix colours as the TLUT: 67 KB, half the RGBA16 strip) only when its map
 * word changes; each frame blits the column span of the non-blank cells of
 * every visible row (a handful of rows during play). */
#include <libdragon.h>
#include <string.h>
#include <stddef.h>
#include "fixed.h"
#include "hud_renderer.h"
#include "msx_ramfs.h"

enum { FIRST_ROW=2, ROWS=28, FIRST_COLUMN=1, COLUMNS=38 };
static const uint8_t *fixed_rom;
static uint16_t palette[256];
static surface_t strip;                    /* 304 x 224 CI8 */
static uint16_t shown[NEO_FIX_WORDS] __attribute__((aligned(4)));
static uint8_t opaque[(NEO_FIX_WORDS+7)/8];   /* bit per cell: it has a non-zero pen (1.1 KB less than a byte each) */
static bool ready,valid;
/* Each row's span of non-blank cells (first column, or COLUMNS when none;
 * last column): recomputed from `opaque` only after a cell was rasterised. */
static uint8_t span_first[ROWS],span_last[ROWS];static bool spans_valid;
static uint32_t shown_serial;

/* A fix palette slot replaced by 16 RGBA5551 colours (the title's list 0A7F02 loads the slots 6 and 7, 009D8C), or
 * given back (NULL): the two slots' own colours are kept here. */
static uint16_t kept[2][16];static uint8_t kept_slot[2];static bool kept_on[2];
void hud_renderer_slot(unsigned slot,const uint16_t *colours) {
    if (slot>15u) return;
    unsigned k=0;
    while (k<2 && !(kept_on[k] && kept_slot[k]==slot)) k++;
    if (!colours) {
        if (k==2) return;
        memcpy(&palette[16*slot],kept[k],32);kept_on[k]=false;
    } else {
        if (k==2) {
            for (k=0;k<2 && kept_on[k];k++) {}
            if (k==2) return;
            kept_on[k]=true;kept_slot[k]=(uint8_t)slot;memcpy(kept[k],&palette[16*slot],32);
        }
        memcpy(&palette[16*slot],colours,32);palette[16*slot]=0;
    }
    data_cache_hit_writeback(palette,sizeof(palette));
}
bool hud_renderer_init(void) {
    /* Read in the boot cinematics' spare time when they ran (main.c,
     * msx_ramfs_preload): the resident copy is used as is. */
    size_t resident=0;const uint8_t *data=msx_ramfs_data("fixed.bin",&resident);
    bool ok;
    if (data && resident==131072) {fixed_rom=data;ok=true;}
    else {
        FILE *f=fopen("rom:/fixed.bin","rb");
        if (!f) {debugf("MSX HUD: rom:/fixed.bin missing, fix layer off\n");return false;}
        uint8_t *copy=malloc(131072);
        ok=copy && fread(copy,1,131072,f)==131072;fclose(f);fixed_rom=copy;
    }
    FILE *p=fopen("rom:/hud-palette.bin","rb");
    if (!ok || !p || fread(palette,2,256,p)!=256) {if (p) fclose(p);debugf("MSX HUD: fix assets incomplete, fix layer off\n");return false;}
    fclose(p);
    for (unsigned i=0;i<256;i++) palette[i]=(uint16_t)(((uint8_t *)&palette[i])[0]<<8|((uint8_t *)&palette[i])[1]);
    data_cache_hit_writeback(palette,sizeof(palette));   // the RDP loads it as the TLUT
    strip=surface_alloc(FMT_CI8,COLUMNS*8,ROWS*8);
    ready=strip.buffer!=NULL;valid=false;spans_valid=false;
    debugf("MSX HUD: fix layer from S-ROM tiles (%s)\n",ready?"on":"no memory");
    return ready;
}
static void raster(unsigned column,unsigned row,uint16_t word) {
    uint8_t *base=(uint8_t *)strip.buffer+(row-FIRST_ROW)*8*strip.stride+(column-FIRST_COLUMN)*8;
    unsigned bank=(word>>12)<<4,tile=word&4095,any=0;
    for (unsigned y=0;y<8;y++) {
        uint8_t *line=base+y*strip.stride;
        for (unsigned x=0;x<8;x++) {unsigned pen=fixed_pixel(fixed_rom,tile,x,y);line[x]=(uint8_t)(bank|pen);any|=pen;}
        data_cache_hit_writeback(line,8);
    }
    {unsigned i=column*32+row;if (any) opaque[i>>3]|=(uint8_t)(1u<<(i&7u)); else opaque[i>>3]&=(uint8_t)~(1u<<(i&7u));}
}
typedef uint32_t __attribute__((may_alias)) hud_pair_t;
_Static_assert(FIRST_ROW%2==0 && ROWS%2==0 && _Alignof(neo_hud_t)>=4 && offsetof(neo_hud_t,fix)%4==0,"HUD word pairs");
void hud_renderer_draw(const neo_hud_t *hud) {
    if (!ready) return;
    if (!valid || hud->serial!=shown_serial) {
        for (unsigned c=FIRST_COLUMN;c<FIRST_COLUMN+COLUMNS;c++) {
            /* The column's 28 words as 14 pairs (FIRST_ROW and ROWS even,
             * fix and shown 4-aligned): an unchanged column is skipped. */
            if (valid) {
                const hud_pair_t *a=(const hud_pair_t *)&hud->fix[c*32+FIRST_ROW],*b=(const hud_pair_t *)&shown[c*32+FIRST_ROW];
                unsigned k=0;while (k<ROWS/2 && a[k]==b[k]) k++;
                if (k==ROWS/2) continue;
            }
            for (unsigned r=FIRST_ROW;r<FIRST_ROW+ROWS;r++) {
                uint16_t w=hud->fix[c*32+r];
                if (!valid || w!=shown[c*32+r]) {shown[c*32+r]=w;raster(c,r,w);spans_valid=false;}
            }
        }
        valid=true;shown_serial=hud->serial;
    }
    if (!spans_valid) {
        for (unsigned r=FIRST_ROW;r<FIRST_ROW+ROWS;r++) {
            unsigned first=COLUMNS,last=0;
            for (unsigned c=FIRST_COLUMN;c<FIRST_COLUMN+COLUMNS;c++) if ((opaque[(c*32+r)>>3]>>((c*32+r)&7u))&1u) {if (first==COLUMNS) first=c;last=c;}
            span_first[r-FIRST_ROW]=(uint8_t)first;span_last[r-FIRST_ROW]=(uint8_t)last;
        }
        spans_valid=true;
    }
    bool mode=false;
    for (unsigned r=FIRST_ROW;r<FIRST_ROW+ROWS;r++) {
        unsigned first=span_first[r-FIRST_ROW],last=span_last[r-FIRST_ROW];
        if (first==COLUMNS) continue;
        if (!mode) {rdpq_mode_push();rdpq_set_mode_copy(true);rdpq_mode_tlut(TLUT_RGBA16);rdpq_tex_upload_tlut(palette,0,256);mode=true;}
        unsigned x0=(first-FIRST_COLUMN)*8,w=(last-first+1)*8,y0=(r-FIRST_ROW)*8;
        rdpq_tex_blit(&strip,(float)(first*8),(float)(r*8-8),&(rdpq_blitparms_t){.s0=(int)x0,.t0=(int)y0,.width=(int)w,.height=8});
    }
    if (mode) rdpq_mode_pop();
}
