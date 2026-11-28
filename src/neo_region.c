#include "neo_region.h"
#include "msx_overlay.h"
/* The bosses' ticks: on the console through their overlay (src/msx_overlay.h). */
#if MSX_OVERLAY
#define BOSS_TICK(id,fn) msx_overlay_tick(id,a,e)
#define CODE_TICK(mod,fn) msx_overlay_code_tick(mod,a,e)
#else
#define BOSS_TICK(id,fn) fn(a,e)
#define CODE_TICK(mod,fn) fn(a,e)
#endif
/* Each mission's own code (region 2, src/msx_overlay.h). */
/* 0AC866 (neo_m3veh.c, family m3veh); MSX_M3VEH=0 turns it back into an
 * explicit stop. */
/* 04A2C2 (neo_m3boss.c, families m3boss<n>): MSX_M3BOSS=0 turns it back
 * into an explicit stop (the script record 2DB5E4 skipped as an unported
 * constructor); its unported attacks and deaths are explicit stops. */
#ifndef MSX_M3BOSS
#define MSX_M3BOSS 1
#endif
#ifndef MSX_M3VEH
#define MSX_M3VEH 1
#endif
#include "region_rom.h"
#ifdef N64
#include "program_file.h"
#endif
#include "neo_boss.h"
#include "neo_end.h"
/* Dispatch of the generic actors by routine label (see neo_region.h) and the
 * ROM data tables they read (data/region_rom.json). */
/* The blobs sorted by address, with the running maximum of their ends: a
 * lookup is a binary search plus a short walk back over the blobs that can
 * still contain the address (the linear scan over every blob was the
 * hottest function of the world update, docs/RENDIMIENTO.md). Same answer as
 * the scan: the most bytes left after the address, the first blob on ties. */
enum { REGION_BLOBS=sizeof(region_blobs)/sizeof(region_blobs[0]) };
static uint16_t blob_order[REGION_BLOBS];
static uint32_t blob_start[REGION_BLOBS],blob_max_end[REGION_BLOBS];
static bool blob_sorted;
static void sort_blobs(void) {
    _Static_assert(REGION_BLOBS<=65536,"blob index is a word");
    for (unsigned i=0;i<REGION_BLOBS;i++) {
        unsigned j=i;
        while (j && region_blobs[blob_order[j-1]].address>region_blobs[i].address) {blob_order[j]=blob_order[j-1];j--;}
        blob_order[j]=(uint16_t)i;
    }
    uint32_t end=0;
    for (unsigned k=0;k<REGION_BLOBS;k++) {
        const region_blob_t *b=&region_blobs[blob_order[k]];
        blob_start[k]=b->address;
        if (b->address+b->length>end) end=b->address+b->length;
        blob_max_end[k]=end;
    }
    blob_sorted=true;
}
static const uint8_t *(*rom_extra)(uint32_t);
const uint8_t *ga_rom(uint32_t address) {
    /* Blobs may overlap (the truck solid box 029BC2 runs into the rectangle
     * 029BCA): take the one with the most bytes left after the address so a
     * reader never runs off the end of a shorter blob. */
    if (!blob_sorted) sort_blobs();
    unsigned lo=0,hi=REGION_BLOBS;                  /* first start > address */
    while (lo<hi) {unsigned m=(lo+hi)/2;if (blob_start[m]<=address) lo=m+1; else hi=m;}
    const uint8_t *best=NULL;uint32_t left=0;unsigned best_index=REGION_BLOBS;
    for (unsigned k=lo;k-- && blob_max_end[k]>address;) {
        unsigned i=blob_order[k];const region_blob_t *b=&region_blobs[i];
        if (address<b->address+b->length) {
            uint32_t l=b->address+b->length-address;
            if (l>left || (l==left && i<best_index)) {left=l;best_index=i;best=b->data+(address-b->address);}
        }
    }
    if (best) return best;
#ifdef N64
    /* Blobs kept in the cartridge (/romblobs.bin, compile_region_rom.py). */
    for (unsigned i=0;i<sizeof(region_cart)/sizeof(region_cart[0]);i++)
        if (address>=region_cart[i].address && address<region_cart[i].address+region_cart[i].length)
            return program_file_rom(region_cart[i].offset+(address-region_cart[i].address));
#endif
    /* The boss's ROM regions (debris lists 0E932A.. read by the generic
     * actors it creates). */
    const uint8_t *boss=neo_boss_rom(address,1);
    if (boss) return boss;
    /* The stage's own ROM data held by its mission pack (the dynamic maps
     * of the 'MSXR' block, Mission 3: scene_stage_rom). */
    return rom_extra?rom_extra(address):NULL;
}
void ga_rom_set_extra(const uint8_t *(*lookup)(uint32_t address)) {rom_extra=lookup;}
/* A dynamic object's cell map (0140C0, object +26): the 10-byte header and its +2 x +3 cells (012938 / 01431A index
 * them), every byte from one contiguous source. A map whose ROM bytes stop short (the Mission 5 boss's 0A2E40 cut at
 * 0A2EF0: its last row read past the blob) gives NULL, an explicit stop, instead of the bytes after the blob. */
const uint8_t *ga_rom_dyn_map(uint32_t address) {
    const uint8_t *m=ga_rom(address);
    if (!m) return NULL;
    uint32_t n=10u+(uint32_t)m[2]*m[3];
    /* One blob holding all n bytes (blobs overlap: ga_rom's pick for the last byte may be another one). */
    if (!blob_sorted) sort_blobs();
    unsigned lo=0,hi=REGION_BLOBS;
    while (lo<hi) {unsigned k=(lo+hi)/2;if (blob_start[k]<=address) lo=k+1; else hi=k;}
    for (unsigned k=lo;k-- && blob_max_end[k]>address;) {
        const region_blob_t *b=&region_blobs[blob_order[k]];
        if (address>=b->address && address+n<=b->address+b->length) return b->data+(address-b->address);
    }
    /* The other sources (the boss's tables, the stage pack's blobs) are contiguous within one record. */
    const uint8_t *boss=neo_boss_rom(address,n);
    if (boss) return boss;
    if (rom_extra) {const uint8_t *p=rom_extra(address);if (p && rom_extra(address+n-1u)==p+(n-1u)) return p;}
    return NULL;
}
/* The tick of a routine label: the first module of the chain below whose
 * predicate takes it (all of them pure functions of the label), memoised
 * per label. Walking the ~55 predicates (many linear table scans) for every
 * actor every update was a tenth of the slow frames (docs/RENDIMIENTO.md). */
static unsigned region_classify(uint32_t r) {
    if (neo_truck_routine(r)) return 1;
    if (neo_m4veh_routine(r)) return 2;
    if (neo_m4boss_routine(r)) return 3;
    if (neo_effects_routine(r)) return 4;
    if (neo_flyer_routine(r)) return 5;
    if (neo_props_routine(r)) return 6;
    if (neo_rest_routine(r)) return 7;
    if (neo_dome_routine(r)) return 8;
    if (neo_barrel_routine(r)) return 9;
    if (neo_wagon_routine(r)) return 10;
    if (neo_arab_routine(r)) return 11;
    if (neo_prisoner_routine(r)) return 12;
    if (neo_item_routine(r)) return 13;
    if (neo_armored_routine(r)) return 14;
    if (neo_secret_routine(r)) return 15;
    if (neo_swords_routine(r)) return 16;
    if (neo_rocket_routine(r)) return 17;
    if (neo_heli_routine(r)) return 18;
    if (neo_camel_routine(r)) return 19;
    if (neo_porter_routine(r)) return 20;
    if (neo_civil_routine(r)) return 21;
    if (neo_slug_routine(r)) return 22;
    if (neo_tank_routine(r)) return 23;
    if (MSX_M3VEH && neo_m3veh_routine(r)) return 24;
    if (neo_slugnoid_routine(r)) return 25;
    if (neo_bullet_routine(r)) return 26;
    if (neo_chaser_routine(r)) return 27;
    if (neo_pweapon_routine(r)) return 28;
    if (neo_goarrow_routine(r)) return 29;
    if (neo_rebel2_routine(r)) return 30;
    if (neo_rebel3_routine(r)) return 31;
    if (neo_m2creature_routine(r)) return 32;
    if (neo_gate_routine(r)) return 33;
    if (neo_crate_routine(r)) return 34;
    if (neo_m2props_routine(r)) return 35;
    if (neo_m3props_routine(r)) return 36;
    if (neo_m4props_routine(r)) return 37;
    if (neo_m5props_routine(r)) return 38;
    if (neo_m6props_routine(r)) return 39;
    if (neo_m6enemy_routine(r)) return 40;
    if (neo_m6boss_routine(r)) return 41;
    if (neo_m5enemy_routine(r)) return 42;
    if (neo_m5train_routine(r)) return 43;
    if (neo_m5mech_routine(r)) return 44;
    if (neo_m5sewer_routine(r)) return 45;
    if (neo_m5boss_routine(r)) return 46;
    if (neo_m3enemy_routine(r)) return 47;
    if (neo_drone_routine(r)) return 48;
    if (neo_m2traps_routine(r)) return 49;
    if (neo_hostage_routine(r)) return 50;
    if (neo_m2boss_routine(r)) return 51;
    if (neo_m3mid_routine(r)) return 52;
    if (MSX_M3BOSS && neo_m3boss_routine(r)) return 53;
    if (neo_ending_world_routine(r)) return 54;
    return 0;
}
enum { REGION_MEMO=256 };
static struct { uint32_t r; uint8_t k,flags; } region_memo[REGION_MEMO];
static unsigned region_slot(uint32_t r) {
    unsigned h=(unsigned)((r*2654435761u)>>24)&(REGION_MEMO-1u);
    if (region_memo[h].r!=r+1u) {
        region_memo[h].r=r+1u;region_memo[h].k=(uint8_t)region_classify(r);
        region_memo[h].flags=(uint8_t)((neo_m3mid_routine(r)?NEO_REGION_M3MID:0u)|(neo_m4boss_routine(r) || neo_m6boss_routine(r)?NEO_REGION_M4M6BOSS:0u)|
            (neo_m2boss_routine(r)?NEO_REGION_M2BOSS:0u));
    }
    return h;
}
static unsigned region_kind(uint32_t r) {return region_memo[region_slot(r)].k;}
unsigned neo_region_flags(uint32_t r) {return region_memo[region_slot(r)].flags;}
/* Same set as the chain (the same predicates, OR-ed). */
bool neo_region_routine(uint32_t r) {return region_kind(r)!=0;}
ga_result_t neo_region_tick(neo_gactor_t *a,neo_genv_t *e) {
    uint32_t r=ga_l(a,0);
    switch (region_kind(r)) {
    case 1: return neo_truck_tick(a,e);
    case 2: return CODE_TICK(MSX_MOD_M4VEH,neo_m4veh_tick);
    case 3: return BOSS_TICK(MSX_OVL_M4BOSS,neo_m4boss_tick);
    case 4: return neo_effects_tick(a,e);
    case 5: return neo_flyer_tick(a,e);
    case 6: return neo_props_tick(a,e);
    case 7: return neo_rest_tick(a,e);
    case 8: return neo_dome_tick(a,e);
    case 9: return neo_barrel_tick(a,e);
    case 10: return neo_wagon_tick(a,e);
    case 11: return neo_arab_tick(a,e);
    case 12: return neo_prisoner_tick(a,e);
    case 13: return neo_item_tick(a,e);
    case 14: return neo_armored_tick(a,e);
    case 15: return neo_secret_tick(a,e);
    case 16: return neo_swords_tick(a,e);
    case 17: return neo_rocket_tick(a,e);
    case 18: return neo_heli_tick(a,e);
    case 19: return neo_camel_tick(a,e);
    case 20: return neo_porter_tick(a,e);
    case 21: return neo_civil_tick(a,e);
    case 22: return neo_slug_tick(a,e);
    case 23: return neo_tank_tick(a,e);
    case 24: return CODE_TICK(MSX_MOD_M3VEH,neo_m3veh_tick);
    case 25: return neo_slugnoid_tick(a,e);
    case 26: return neo_bullet_tick(a,e);
    case 27: return neo_chaser_tick(a,e);
    case 28: return neo_pweapon_tick(a,e);
    case 29: return neo_goarrow_tick(a,e);
    case 30: return neo_rebel2_tick(a,e);
    case 31: return neo_rebel3_tick(a,e);
    case 32: return CODE_TICK(MSX_MOD_M2CREATURE,neo_m2creature_tick);
    case 33: return neo_gate_tick(a,e);
    case 34: return neo_crate_tick(a,e);
    case 35: return CODE_TICK(MSX_MOD_M2PROPS,neo_m2props_tick);
    case 36: return CODE_TICK(MSX_MOD_M3PROPS,neo_m3props_tick);
    case 37: return CODE_TICK(MSX_MOD_M4PROPS,neo_m4props_tick);
    case 38: return CODE_TICK(MSX_MOD_M5PROPS,neo_m5props_tick);
    case 39: return CODE_TICK(MSX_MOD_M6PROPS,neo_m6props_tick);
    case 40: return CODE_TICK(MSX_MOD_M6ENEMY,neo_m6enemy_tick);
    case 41: return BOSS_TICK(MSX_OVL_M6BOSS,neo_m6boss_tick);
    case 42: return CODE_TICK(MSX_MOD_M5ENEMY,neo_m5enemy_tick);
    case 43: return CODE_TICK(MSX_MOD_M5TRAIN,neo_m5train_tick);
    case 44: return CODE_TICK(MSX_MOD_M5MECH,neo_m5mech_tick);
    case 45: return CODE_TICK(MSX_MOD_M5SEWER,neo_m5sewer_tick);
    case 46: return BOSS_TICK(MSX_OVL_M5BOSS,neo_m5boss_tick);
    case 47: return neo_m3enemy_tick(a,e);
    case 48: return neo_drone_tick(a,e);
    case 49: return CODE_TICK(MSX_MOD_M2TRAPS,neo_m2traps_tick);
    case 50: return neo_hostage_tick(a,e);
    case 51: return neo_m2boss_tick(a,e);
    case 52: return CODE_TICK(MSX_MOD_M3MID,neo_m3mid_tick);
    case 53: return BOSS_TICK(MSX_OVL_M3BOSS,neo_m3boss_tick);
    case 54: return e->end_ram?BOSS_TICK(MSX_OVL_ENDING,neo_ending_tick):(ga_fail(e,r),GA_UNSUPPORTED);
    default: break;
    }
    ga_fail(e,r);return GA_UNSUPPORTED;
}
