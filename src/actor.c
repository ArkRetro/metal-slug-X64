#include "neo_region.h"
#include "actor.h"
#include "gameplay.h"
#include "scene_assets.h"
#include "scene_renderer.h"
#include "scene_clock.h"
#include "msx_vi.h"
#include "visual_config.h"
#include "neo_collision.h"
#include "vehicle_renderer.h"
#include "retro_events.h"
#include "mission_camera.h"
#include "msx_perf.h"
#include "msx_diag.h"
#include "msx_stick.h"
#include "game_audio.h"
#include "msx_audio.h"
#include "boss_renderer.h"
#include "marco_visual.h"
#include "marco_renderer.h"
#include "hud_renderer.h"
#include "neo_pause.h"
#include "msx_character.h"
#include "neo_text.h"
#include "msx_overlay.h"
#include <stdio.h>

static msx_game_t game;
static bool death_logged;
/* R (the bomb, the arcade's C) still held from the test menu's L+R/Z+R
 * combo: no bomb until it is released (docs/CONTROLES.md). */
static bool bomb_held_from_menu;
static bool diagnostics,diagnostics_was_down;
static bool has_entry;
static int32_t entry_x,entry_y,entry_vx,entry_vy;static bool entry_descent;
/* reset_game has just begun this entry's descent (actor_prepare_descent
 * before actor_init): actor_begin_descent need not run it again (~60 ms of
 * the boot's mission handoff). */
static bool descent_fresh;
static unsigned animation_started;
static scene_clock_t simulation_clock;
#ifdef MSX_TESTPAD
unsigned msx_testpad_steps(unsigned steps,unsigned kind);
#endif
enum { MSX_FRAME_STEPS=2 };   /* simulation steps a frame may run: one original update (003AE0 awaits two vblanks) */
/* One Neo Geo vblank per VI field where the VI runs at the Neo Geo's refresh (src/msx_vi.h, NTSC); the CPU count
 * at 59.185606 Hz elsewhere. */
static unsigned simulation_steps(void) {
    if (get_tv_type()==TV_NTSC) return scene_clock_rate_steps(&simulation_clock,msx_vi_count(),MSX_VI_STEP_NUM,MSX_VI_STEP_DEN,MSX_FRAME_STEPS);
    return scene_clock_steps(&simulation_clock,TICKS_READ(),TICKS_PER_SECOND,MSX_FRAME_STEPS);
}
static bool pending_a,pending_b;
/* The original's pause 015520 (neo_pause.h, docs/PAUSA.md). The N64 START
 * is the Neo Geo SELECT while the game is played. pause_start/pause_a/
 * pause_b: the button history of the presented frames (03CB3A);
 * pause_select: a press waiting for its turn; pause_vblanks: the vblanks of
 * the paused turns (two each, 003AE0); pause_prev: 10C35C of the last turn. */
static neo_pause_t pause;
static bool pause_start,pause_a,pause_b,pause_select;
static unsigned pause_vblanks,pause_count,pause_turns;
static uint8_t pause_prev;
static int previous_animation=-1;
static const color_t ink={8,16,32,255};
static unsigned observed_projectiles;
static bool observed_wreck_contact;
/* Campaign Marco: original programs (marco_visual.c) drawn from the audited
 * descriptor parts; the historical six-state banks remain only as fallback
 * when romfs/marco is absent. */
static marco_visual_t marco;static bool marco_native;static unsigned marco_shots,marco_failures,marco_grenades,marco_cfires,marco_knives;
/* Reference cartridge of Mission 2 only (mslugx-m2-reference.z64, never a
 * release): the game jumps to this mission's first record at the first
 * frame instead of playing Mission 1. */
#ifndef MSX_REFERENCE_START_MISSION
#define MSX_REFERENCE_START_MISSION 0
#endif
/* Transition cartridge (mslugx-m1end.z64, never a release): the release game
 * whose Mission 1 ends (018F40, mission step 2) this many updates after the
 * landing, to check the mission end, the tally, the fade and Mission 2's
 * first stage (load, fade-in, MISSION 2 START, walk-in, music) quickly. */
#ifndef MSX_TEST_QUICK_END
#define MSX_TEST_QUICK_END 0
#endif
/* Mission packs (docs/MISION2.md "Fase 2"): the stage the flow selected,
 * loaded at its 0183D0. The pack holds the mission's stage records in play
 * order: index = 42FA (Mission 2: 0..2 for stages 1..3; Mission 3: its one
 * stage 4, docs/MISION3.md). The pack's descriptor must be the flow's. */
/* Frames keep presenting while a stage loads (the original loads behind
 * its wipe/fade, 3AED8/3AEF0, with the screen black): between chunk loads
 * the frame actor_draw holds is shown cleared to black every ~33 ms and the
 * next one is taken when the display frees it (display_try_get: the load
 * never waits for a blank; at the end, display_get). */
static surface_t **load_target;static bool load_shown_pending;static uint32_t load_shown_at,load_presents,load_gap;
static void load_idle(void) {
    msx_audio_idle();
    if (!load_target) return;
    if (load_shown_pending) {
        surface_t *s=display_try_get();
        if (s) {*load_target=s;load_shown_pending=false;}
        return;
    }
    if (TICKS_SINCE(load_shown_at)<TICKS_FROM_MS(33)) return;
    uint32_t gap=TICKS_SINCE(load_shown_at);if (gap>load_gap) load_gap=gap;
    rdpq_attach_clear(*load_target,NULL);rdpq_detach_show();
    load_shown_pending=true;load_shown_at=TICKS_READ();load_presents++;
}
static void load_idle_end(void) {
    if (load_target && load_shown_pending) {*load_target=display_get();load_shown_pending=false;}
}
static bool load_stage(void) {
    unsigned index=game.flow.record_index;
    scene_assets_set_load_idle(load_idle);load_shown_at=TICKS_READ();load_presents=load_gap=0;
    bool loaded=scene_stage_load(index);
    {uint32_t gap=TICKS_SINCE(load_shown_at);if (gap>load_gap) load_gap=gap;}
    load_idle_end();
    debugf("MSX stage load frames: %lu black frames shown, longest gap %lu us\n",(unsigned long)load_presents,(unsigned long)TICKS_TO_US(load_gap));
    if (!loaded) return false;
    const scene_stage_t *st=scene_stage();
    if (st->descriptor!=game.flow.descriptor) {debugf("MSX stage %u: pack descriptor %06lX is not the flow's %06lX (explicit stop)\n",index+1u,(unsigned long)st->descriptor,(unsigned long)game.flow.descriptor);return false;}
    neo_collision_set_grid(st->grid,st->grid_dynamic,st->unknown,st->columns,st->rows);neo_collision_set_row_origin(st->grid_row0);neo_collision_set_ring(st->ring);
    /* 1805C on the mission's first record: the sound driver reset 03
     * (0120F8 via 01205E) and the mission actor's +80 = FFFF (01829E), so
     * the descriptor's music is requested again (018412..01842E). */
    if (game.flow.record_index==0) game_audio_mission_start();
    game_audio_stage_music(neo_mission_music(&game.flow));   /* 018412..01842E */
    msx_audio_idle();
    scene_renderer_stage_changed();msx_audio_idle();   /* 0.1 s for Mission 4: the audio is served between its steps too */
    /* The stage's own ROM data in the pack (Mission 3 'MSXR': the dynamic
     * maps of the platform 0B9286 and the others) for the generic actors. */
    ga_rom_set_extra(scene_stage_rom);neo_world_set_program_extra(scene_stage_program);
    if (st->dynamic_map_count) debugf("MSX stage %u: %u dynamic maps from the pack's map reconnaissance\n",index+1,st->dynamic_map_count);
    neo_world_stage_t ws={st->script,st->script_len,st->script_rom,st->camera_list,st->camera_len,st->camera_rom};
    /* 019604 record +2: the x the player is placed at (0x68 from the left). */
    int start_x=st->players_len>=4?(int)(int16_t)(st->players[2]<<8|st->players[3]):0x68;
    /* 01846C: the stage record's +0E is the player's entry record (019604
     * A0): x, y, flags, speed, kind +8 (0C1260). Mission 2: kinds 6/3, x
     * 0x68 (the walk-in); Mission 3 (0173F6 -> 2D5E7C): kind 2, x 0x48. */
    const uint8_t *rec=ga_rom(game.flow.record+0xeu);
    uint32_t entry=rec?(uint32_t)rec[0]<<24|(uint32_t)rec[1]<<16|(uint32_t)rec[2]<<8|rec[3]:0;
    const uint8_t *er=entry?ga_rom(entry):NULL;
    msx_audio_idle();
    msx_game_begin_stage(&game,&ws,start_x,st->camera_max);
    msx_audio_idle();
    if (er && er[8]==2u) {
        /* 0196E8: x - the root's x (-10 at the stage start) when +4 is set, y +
         * 100 - the root's y (100) when +5 is set; 0C15B4 waits for the stage
         * loop and descends (msx_game_stage_descent_at). */
        int ex=(int16_t)(er[0]<<8|er[1])+(er[4]?0x10:0),ey=(int16_t)(er[2]<<8|er[3])+(er[5]?0:0x100);
        msx_game_stage_descent_at(&game,ex,ey);
        debugf("MSX stage entry %06lX kind 2 (0C15B4): the parachute descent from (%d, %d) after the fade-in\n",(unsigned long)entry,ex,ey);
    }
    if (er && er[8]==3u && !er[5]) {
        bool on=msx_game_stage_entry_walk(&game,(int16_t)(er[2]<<8|er[3]));
        debugf("MSX stage entry %06lX kind 3 (0C14E6): x 0, floor below y %d of the terrain: %s y=%d\n",(unsigned long)entry,(int16_t)(er[2]<<8|er[3]),
            on?"found":"none (scan kept)",(int)((56*MSX_UNIT-game.y)/MSX_UNIT));
    }
    /* 019604 +4: the stage's respawn entries (019658/0196E8, B33). */
    game.respawn_table=st->players;game.respawn_length=st->players_len;
    /* The exit kind (fade-in, wipe) and the stage loop run in the game's
     * updates (gameplay.c, stage_entry_step). */
    if (game.mission_start) debugf("MSX mission start 1805C: weapon=%u bombs=%u rescued=%u\n",(unsigned)marco_weapons_id(&game.world.weapons,0),
        (unsigned)marco_weapons_bomb_count(&game.world.weapons,0),(unsigned)game.world.ga_flags.rescued[0]);
    debugf("MSX mission %u stage %u start: record %06lX descriptor %06lX camera list %06lX script %06lX (%u bytes) walk-in to x=%d weapon=%u form=%u\n",
        (unsigned)game.flow.mission+1u,(unsigned)game.flow.stage,(unsigned long)game.flow.record,(unsigned long)game.flow.descriptor,
        (unsigned long)st->camera_rom,(unsigned long)st->script_rom,st->script_len,start_x,
        (unsigned)marco_weapons_id(&game.world.weapons,0),(unsigned)game.world.weapon_player.form93);   /* B40 */
    return true;
}
/* The flow's mission (42F4) from its first record: pack and stage 1. */
static bool enter_mission(void) {
    for (unsigned k=0;k<40 && !game.flow.load && game.flow.state!=NEO_MISSION_PLAYING;k++) neo_mission_update(&game.flow);
    if (!scene_mission_load(game.flow.index+1u)) return false;
    msx_audio_idle();
    msx_overlay_mission(game.flow.index+1u);   /* the mission's boss code (src/msx_overlay.h) */
    msx_audio_idle();
    return load_stage();
}
static void leave_mission(void) {
    if (!scene_stage()) return;
    scene_assets_set_load_idle(msx_audio_idle);   /* Mission 1's map chunks loaded again: the audio served between them */
    scene_mission_unload();neo_collision_set_grid(NULL,NULL,NULL,0,0);scene_renderer_stage_changed();
}
static void reset_game(void) {
    msx_diag_event(MSX_EV_RESET,game.flow.mission+1u,game.deaths,(uint32_t)game.camera);
    if (pause.owner) {   /* a reset while paused (R no longer resets: docs/CONTROLES.md): the game starts again (0153F0), fade and animation as before it */
        neo_pause_input_t in={2,0,{1,0},{0,0}};uint8_t pressed[2]={0,0};
        neo_pause_turn(&pause,&in,pressed,&game.hud,&game.fade,&game.lspc);
        debugf("MSX PAUSE off (reset)\n");
    }
    neo_pause_init(&pause);pause_select=false;pause_vblanks=0;
    marco_visual_reset(&marco);marco_shots=0;marco_grenades=marco_cfires=marco_knives=0;
    observed_wreck_contact=false;
    leave_mission();
    descent_fresh=false;
    if (has_entry && entry_descent) {msx_game_begin_descent(&game,entry_x,entry_y,entry_vx,entry_vy);
#if !MSX_VEHICLE_REFERENCE
        descent_fresh=true;   // the vehicle reference below changes the game: begun again then
#endif
    }
    else if (has_entry) {bool valid=msx_game_begin_at(&game,entry_x,entry_y);assert(valid);(void)valid;}
    else msx_game_init(&game);
#if MSX_VEHICLE_REFERENCE
    msx_game_vehicle_reference(&game);vehicle_renderer_load();
    debugf("MSX vehicle reference encounter\n");
#endif
    game_audio_stage_music(0x0021);   /* Mission 1's descriptor +C */
    game_audio_sync(&game);
}
#if MSX_RETRO25D
static retro_events_t depth_events;
static float depth_support_y(void) {
    neo_surface_t support;
    if (neo_surface_at(game.x,56*MSX_UNIT-game.y,0,256*MSX_UNIT,&support))
        return 248.0f-(float)support.height/MSX_UNIT;
    return 192.0f+(float)msx_ground_offset(game.x)/MSX_UNIT;
}
#endif

static void draw_frame(unsigned bank_id,unsigned frame,int center,int dy,bool mirror,bool flash) {
    const scene_bank_t *bank=scene_bank(bank_id);
    const scene_image_t *im=scene_frame(bank_id,frame);
    int x=center-bank->width/2+(mirror?bank->width-im->x-im->width:im->x);
    scene_render_image(im,x,136+dy+game.camera_height+im->y,mirror,flash);
}
/* One native animation draw (original 004364 record): descriptor parts from
 * the scene pack, logical palette resource resolved through the pack's
 * palette table, mirrored draws one pixel left (observed, see
 * tools/export_soldier_sprites.py). Screen y = 248 - original y (+ the
 * camera height applied to every gameplay sprite). */
static unsigned native_missing_descriptor,native_missing_palette,native_missing_palette_id;static uint32_t native_missing_tag;
#ifdef MSX_TESTPAD
static unsigned native_drawn_385;static uint32_t native_drawn_385_tag;
#endif
static int native_screen_y(uint16_t projected_y) {
    /* The projected word already includes the scene root (camera height). */
    return MSX_SCREEN_BASE_Y-((int)(int16_t)projected_y-MSX_PROJECTED_BASE_Y);
}
static void draw_native_parts(const neo_world_draw_t *d,bool request_only);
static uint16_t end_mix_target;   /* the 009CCE target of an end-list draw (draw_end); 0: the world's table */
/* Actor sprite parts may be deferred a frame when their chunk is not
 * resident and the frame's synchronous decode budget is spent. */
static void draw_native(const neo_world_draw_t *d,bool request_only) {
    if (!request_only) scene_render_set_deferrable(true);
    draw_native_parts(d,request_only);
    if (!request_only) scene_render_set_deferrable(false);
}
static void draw_native_parts(const neo_world_draw_t *d,bool request_only) {
    if (d->kind==NEO_WORLD_BOSS) {
        /* Boss entries: column cut and palette resource (boss_renderer.c). */
        neo_anim_draw_t a={d->descriptor,d->x,d->y,d->attributes,0};
        boss_render_draw(&a,d->palette,0,d->flash && (game.ticks&1),request_only);
        return;
    }
    const scene_native_descriptor_t *desc=scene_native_descriptor(d->descriptor);
    if (!desc) {native_missing_descriptor++;native_missing_tag=d->descriptor;return;}
    if (!desc->count) return;   /* the empty descriptor (1C3F06): nothing drawn, no palette asked (the beam 0A1D20 sets none) */
    int palette=scene_native_palette(d->palette);
    if (palette<0) {native_missing_palette++;native_missing_palette_id=d->palette;native_missing_tag=d->descriptor;palette=scene_native_palette(0x20e);}
#ifdef MSX_TESTPAD
    else if (d->palette==0x385u) {native_drawn_385++;native_drawn_385_tag=d->descriptor;}   /* diag: soldier charred (04061C) */
#endif
    if (d->mix_weight) {
        /* 009CCE with no exported mix (the credits): weight 31 or more shows the target; else the two palettes'
         * ROM words (resource 8000 | n of the pack) are mixed for this frame (005EA0, neo_palmix_run.h). */
        const uint16_t target=end_mix_target?end_mix_target:game.world.mix_targets[d->mix_target&3u];
        int mixed=-1;
        if (d->mix_weight>=0x1fu) mixed=scene_native_palette(target);
        else {
            int ra=scene_native_palette(0x8000u|d->palette),rc=scene_native_palette(0x8000u|target);
            if (ra>=0 && rc>=0) mixed=scene_render_mixed_palette((unsigned)ra,(unsigned)rc,d->mix_weight,ga_rom(0x51d8));
        }
        if (mixed<0) {native_missing_palette++;native_missing_palette_id=0x8000u|d->palette;native_missing_tag=d->descriptor;}
        else palette=mixed;
    }
    /* Attribute bit 0 mirrors, bit 1 flips vertically (the H bullets'
     * 32 directions 22C3BE are 9 shapes with both flips; ignoring bit 1
     * drew the bullets going up-right as "\", MiSTer report). Parts are
     * placed as marco_renderer.c does: -(y+height)-1 when flipped. */
    bool mirror=(d->attributes&1u)!=0,flip_y=(d->attributes&2u)!=0;
    int origin_y=native_screen_y(d->y);
    for (unsigned i=0;i<desc->count;i++) {
        const scene_image_t *im=scene_frame(SCENE_NATIVE,desc->first+i);
        if (request_only) {scene_request_image(im,2);continue;}
        scene_image_t part=*im;part.palette=(uint16_t)palette;
        if (d->zoom_x!=0xff || d->zoom_y!=0xff) {
            /* Shrunk sprite (+12/+13): offsets and size scaled about the
             * actor's point (render approximation of the hardware shrink). */
            float sx=(d->zoom_x+1)/256.0f,sy=(d->zoom_y+1)/256.0f;
            float w=im->width*sx,h=im->height*sy;
            float x=mirror?(int16_t)d->x-(im->x+im->width)*sx-1:(int16_t)d->x+im->x*sx;
            float y=flip_y?origin_y-(im->y+im->height)*sy-1:origin_y+im->y*sy;
            if (x+w<=0 || x>=320 || y+h<=0 || y>=240) continue;
            scene_render_sprite_scaled(&part,x,y,w,h,mirror,flip_y,d->flash && (game.ticks&1));
            continue;
        }
        int x=mirror?(int)(int16_t)d->x-(im->x+im->width)-1:(int)(int16_t)d->x+im->x;
        int y=flip_y?origin_y-(im->y+im->height)-1:origin_y+im->y;
        if (x+im->width<=0 || x>=320 || y+im->height<=0 || y>=240) continue;
        scene_render_sprite(&part,x,y,mirror,flip_y,d->flash && (game.ticks&1));
    }
}
static bool ending_layers;      /* this frame shows one of the ending's screens with maps (the last screen, the title's logo) */
static bool ending_pack_wait;   /* the results began in this frame's update: the ending's pack is loaded at the next frame's top */
static void draw_end(const neo_end_draw_t *e,bool request_only) {
    if (ending_pack_wait) return;
    /* The sprite list's y word reaches the LSPC modulo 512 lines (SCB3 has 9 bits): the ranking's picture 0580A2 is
     * listed at y = FF80 (01ACF2 with -0x80) and stands where 0x180 does (MAME capture T1, VRAM 72900: its sprites at
     * the raster lines 8 / 48, as the results' dial at 0x180). The word's line, or the one 512 above when that is
     * below the screen. */
    uint16_t y=(uint16_t)(e->y&0x1ffu);
    if (MSX_SCREEN_BASE_Y-((int)y-MSX_PROJECTED_BASE_Y)>=240) y=(uint16_t)(y+0x200u);
    neo_world_draw_t d={e->descriptor,e->x,y,e->attributes,e->palette,false,NEO_WORLD_GACTOR,e->zoom_x,e->zoom_y,0,e->mix_target?e->mix_weight:0,0};
    end_mix_target=e->mix_target;draw_native(&d,request_only);end_mix_target=0;
}
static void draw_projectile(const msx_bullet_t *bullet,unsigned owner) {
    const scene_bank_t *bank=scene_bank(SCENE_PROJECTILES);
    const scene_image_t *im=scene_frame(SCENE_PROJECTILES,0);
    bool mirror=bullet->direction<0;
    int x=bullet->x-game.camera-bank->width/2+(mirror?bank->width-im->x-im->width:im->x);
    int y=bullet->y+game.camera_height-bank->height/2+im->y;
    scene_render_image(im,x,y,mirror,false);
    unsigned observed=1u<<(owner*2+mirror);
    if (!(observed_projectiles&observed)) {
        observed_projectiles|=observed;
        debugf("MSX projectile sprite owner=%u direction=%d size=%ux%u\n",owner,bullet->direction,im->width,im->height);
    }
}
static int heap_used_kb(void) { heap_stats_t h;sys_get_heap_stats(&h);return h.used/1024; }
void actor_init(void) {
    assertf(msx_game_layout==MSX_GAME_LAYOUT,"stale gameplay object: msx_game_t layout %08lx, actor.c %08lx (rebuild)",
        (unsigned long)msx_game_layout,(unsigned long)MSX_GAME_LAYOUT);
    uint32_t began=TICKS_READ();int k[6];k[0]=heap_used_kb();
    /* The audio served between the warm-up's chunk loads and the steps of
     * a stage change (the entry's handoff: 0.4 s with the AI unfed). */
    scene_assets_set_load_idle(msx_audio_idle);scene_renderer_set_load_idle(msx_audio_idle);
    scene_assets_init();uint32_t t1=TICKS_READ();k[1]=heap_used_kb();scene_renderer_init();uint32_t t2=TICKS_READ();k[2]=heap_used_kb();reset_game();uint32_t t3=TICKS_READ();k[3]=heap_used_kb();
    /* The parts the boot movies' spare time did not load (another
     * character's: 0.19 s), one at a time with the audio served between. */
    while (marco_renderer_preload(TICKS_READ()+TICKS_FROM_MS(30),0)) msx_audio_idle();
    marco_native=marco_renderer_load();uint32_t t4=TICKS_READ();k[4]=heap_used_kb();
    hud_renderer_init();uint32_t t5=TICKS_READ();k[5]=heap_used_kb();
    scene_assets_check_budget();
    debugf("MSX actor_init %lu us (scene %lu renderer %lu reset %lu marco %lu hud %lu) heap +%d KB (scene %d renderer %d reset %d marco %d hud %d)\n",(unsigned long)TICKS_TO_US(TICKS_READ()-began),
        (unsigned long)TICKS_TO_US(t1-began),(unsigned long)TICKS_TO_US(t2-t1),(unsigned long)TICKS_TO_US(t3-t2),(unsigned long)TICKS_TO_US(t4-t3),(unsigned long)TICKS_TO_US(t5-t4),
        k[5]-k[0],k[1]-k[0],k[2]-k[1],k[3]-k[2],k[4]-k[3],k[5]-k[4]);
    debugf("MSX marco native animation %s (%u poses)\n",marco_native?"loaded":"missing: six-state fallback",marco_native?marco_renderer_count():0u);
#if MSX_RETRO25D
    scene_render_set_depth_mode(true);debugf("MSX DEPTH mode enabled (depth25d default)\n");
#endif
    debugf("MSX v10 scene loaded: original collision grid + slope motion\n");
    if (msx_reference_invulnerable) debugf("MSX reference build: player invulnerable (not a release)\n");
}
bool actor_begin_mission(int32_t world_x,int32_t world_y) {
    if (!msx_game_begin_at(&game,world_x,world_y)) return false;
    has_entry=true;entry_x=world_x;entry_y=world_y;
    previous_animation=-1;pending_a=pending_b=pause_a=pause_b=false;
    scene_clock_reset(&simulation_clock);scene_render_forget_texture();
    game_audio_sync(&game);
    debugf("MSX mission handoff x=%ld y=%ld\n",(long)world_x,(long)world_y);
    return true;
}
/* The handoff at the start of the parachute descent (MAME 3860). */
void actor_prepare_descent(int32_t world_x,int32_t world_y,int32_t vx,int32_t vy) {
    has_entry=true;entry_descent=true;entry_x=world_x;entry_y=world_y;entry_vx=vx;entry_vy=vy;
}
void actor_begin_descent(int32_t world_x,int32_t world_y,int32_t vx,int32_t vy) {
    if (!(descent_fresh && has_entry && entry_descent && entry_x==world_x && entry_y==world_y && entry_vx==vx && entry_vy==vy))
        msx_game_begin_descent(&game,world_x,world_y,vx,vy);
    descent_fresh=false;
    has_entry=true;entry_descent=true;entry_x=world_x;entry_y=world_y;entry_vx=vx;entry_vy=vy;
    previous_animation=-1;pending_a=pending_b=pause_a=pause_b=false;
    scene_clock_reset(&simulation_clock);scene_render_forget_texture();
    game_audio_sync(&game);
    debugf("MSX mission handoff (descent) x=%ld y=%ld vx=%ld vy=%ld\n",(long)world_x,(long)world_y,(long)vx,(long)vy);
}
void actor_set_active(bool active) {
    (void)active;scene_clock_reset(&simulation_clock);pending_a=pending_b=false;
}
/* Window A (B26): the vehicle renderer, then the sprites without +15 bit
 * 2 in +1E order with player 1 at its +1E (msx_game_depth; it is near the
 * list head, so it draws under an actor of the same word): the parachute
 * canopy (+1E = the player's - 1) right before it and the landing marker
 * (+1E = FFFE) at its word. */
/* Mission 3 mid-boss 0A4A94: its layer object 10E8C6 (neo_m3mid.c) as the
 * blocks 0C714E left (world m3grid), block (c, r) at x = +14 + 16 c, image
 * y = 337 - +18 + 16 r (MAME SCB of the layer's columns, captures-m3boss
 * spr 134100/135000), with the frames F0000000 | code << 2 | flip and the
 * palette F000 | number of tools/export_m3_overlay.py. Under every sprite
 * of window A (the original draws it as layer 2, under the foreground
 * 10C72E: approximation). */
#ifdef MSX_HAS_M3MID
static unsigned m3_overlay_missing;
static void draw_m3_overlay(bool request_only) {
    const neo_world_t *w=&game.world;
    if (!w->m3layer_used || !w->m3layer_map) return;
    int x0=(int16_t)(w->m3layer[0x14]<<8|w->m3layer[0x15]),y0=(int16_t)(w->m3layer[0x18]<<8|w->m3layer[0x19]);
    for (unsigned c=0;c<19;c++) for (unsigned r=0;r<10;r++) {
        uint32_t b=w->m3grid[c*10+r];uint16_t code=(uint16_t)(b>>16),attr=(uint16_t)b;
        if (!code) continue;
        int x=x0+16*(int)c,y=8+337-y0+16*(int)r;
        if (x+16<=0 || x>=320 || y+16<=0 || y>=240) continue;
        uint32_t full=code|((uint32_t)(attr>>4)&15u)<<16;
        const scene_native_descriptor_t *desc=scene_native_descriptor(0xf0000000u|full<<2|(attr&3u));
        int palette=scene_native_palette(0xf000u|(attr>>8));
        if (!desc || !desc->count || palette<0) {m3_overlay_missing++;continue;}
        const scene_image_t *im=scene_frame(SCENE_NATIVE,desc->first);
        if (request_only) {scene_request_image(im,2);continue;}
        scene_image_t part=*im;part.palette=(uint16_t)palette;
        scene_render_sprite(&part,x,y,false,false,false);
    }
}
#endif
/* Mission 4 boss 02267E (docs/MISION4.md "Jefe en juego"): its layer object
 * 10D7B6 (world m4layer) as the hardware shows it, measured on run4's VRAM
 * dumps 157620..161400: the sprite of column n (n < 20, the boss maps' width)
 * has SCB4 = +84 << 7 + 0x800 n (x = +84 + 16 n; 0C75EE gives it height 0
 * when x is outside [-8, 312)) and SCB3 = (+86 << 7) + word n of the column
 * table +42 (Y = its bits 15..7, height its bits 5..0); its tile slot t
 * (0C714E: map row r of the map last written there at slot m4col_top + r)
 * shows on the capture at y = (496 - Y + 16 t) mod 512 when t < height. The
 * boss maps 02225E + 22 k are the pack's layer-2 cells at x 0x4000 + 512 k
 * (tools/export_stage_rom.py --actor-maps): map column n, row r at
 * (0x4000 + 512 k + 16 n, 16 r); port y = capture y + 8. A column whose
 * visible rows are not one run is not drawn and counted (none seen). */
#ifdef MSX_HAS_M3MID
enum { M4_BOSS_MAPS=0x02225Eu,M4_BOSS_MAP_BYTES=22,M4_BOSS_MAP_COUNT=15,M4_BOSS_PAGE=0x4000,M4_BOSS_LAYER=2 };
/* The Mission 6 last enemy's second form (neo_m6boss.c k41e02): the map 04522E (0x1A x 8 blocks) on the same layer object,
 * the pack's layer-2 cells at x 0x4000 of stage 3 (tools/build_mission6.sh --actor-maps 04522E:1:2:0x4000). */
enum { M6_BOSS_MAP=0x04522Eu };
static unsigned m4_layer_unsupported;
/* The second form's layer: its palette number 56 is the hardware slot 0x38, whose colours 0421E4 (neo_m6boss.c) sets with
 * 009CCE every 12 frames, 10C / 10D / 10E in turn (DA while the body flashes), always with the weight 0x20: the slot shows
 * the target itself (005978; tools/palette_mix.py). run4's 42 palette snapshots 346200..358500 hold in slot 56 exactly the
 * ROM palettes 10C, 10D, 10E or DA, nothing else. The pack's cells of 04522E carry the colours of 348300 (10C); the ring
 * draws them with the palette of the slot's target. A weight 1..30 (a mix: 0421E4 never asks it) or a target the pack
 * does not carry is not drawn: counted (`m6_slot38_missing`). */
static unsigned m6_slot38_missing;static int m6_cell_pal=-2;
static void m6_layer_palette(bool on) {
    const neo_world_t *w=&game.world;int from=-1,to=-1;
    if (on && m6_cell_pal==-2) {
        unsigned n;const scene_map_cell_t *c=scene_map_cells(&n);m6_cell_pal=-1;
        for (unsigned i=0;i<n;i++) if (c[i].layer==M4_BOSS_LAYER && c[i].x>=M4_BOSS_PAGE) {m6_cell_pal=scene_map_image(scene_cell_phase(&c[i],0))->palette;break;}
        int p=scene_native_palette(0x10c);
        debugf("MSX M6 layer palette: cells %d, 10C %d, colours equal %d\n",m6_cell_pal,p,
            m6_cell_pal>=0 && p>=0 && !memcmp(scene_palette((unsigned)m6_cell_pal)+1,scene_palette((unsigned)p)+1,30));
    }
    if (!on) m6_cell_pal=-2;
    else if (w->slot38_target) {
        if (w->slot38_weight>=0x1fu) to=scene_native_palette(w->slot38_target);
        if (to>=0 && m6_cell_pal>=0) from=m6_cell_pal; else m6_slot38_missing++;
    }
    scene_render_set_ring_palette(M4_BOSS_LAYER,from,to);
}
static void m4_boss_layer(void) {
    const neo_world_t *w=&game.world;
    int16_t map_x[32],rise[32],y0[32],y1[32];bool any=false,m6=false;
    for (unsigned n=0;n<32;n++) {map_x[n]=INT16_MIN;rise[n]=y0[n]=y1[n]=0;}
    if (w->m4layer_used && w->m4layer_map) {
        const uint8_t *b=w->m4layer;
        uint16_t w84=(uint16_t)(b[0x84]<<8|b[0x85]),w86=(uint16_t)(b[0x86]<<8|b[0x86+1]);
        for (unsigned n=0;n<32;n++) {
            uint32_t m=w->m4col_map[n];
            if (!m) continue;
            unsigned page;
            if (m==M6_BOSS_MAP) {page=0;m6=true;}
            else if (m<M4_BOSS_MAPS || (m-M4_BOSS_MAPS)%M4_BOSS_MAP_BYTES || (m-M4_BOSS_MAPS)/M4_BOSS_MAP_BYTES>=M4_BOSS_MAP_COUNT) {m4_layer_unsupported++;continue;}
            else page=(m-M4_BOSS_MAPS)/M4_BOSS_MAP_BYTES;
            int16_t x=(int16_t)(w84+16u*n);
            if (x<-8 || x>=312) continue;
            uint16_t scb3=(uint16_t)((uint16_t)(w86<<7)+(uint16_t)(b[0x42+2*n]<<8|b[0x43+2*n]));
            unsigned h=scb3&0x3fu,top=w->m4col_top[n];
            if (h>32u) {m4_layer_unsupported++;continue;}
            int yt=(496-(int)(scb3>>7))&511,r=(yt+16*(int)top)&511;if (r>=256) r-=512;
            int first=-1,last=-1;bool split=false;
            for (unsigned sr=0;sr<13;sr++) if (((top+sr)&31u)<h) {if (last>=0 && last!=(int)sr-1) split=true;if (first<0) first=(int)sr;last=(int)sr;}
            if (split) {m4_layer_unsupported++;continue;}
            if (first<0) continue;
            map_x[n]=(int16_t)(M4_BOSS_PAGE+512*(int)page+16*(int)n);
            rise[n]=(int16_t)r;y0[n]=(int16_t)(8+r+16*first);y1[n]=(int16_t)(8+r+16*(last+1));any=true;
        }
        /* The ring's x is the column 0 one (+84). */
        scene_render_set_layer_columns(M4_BOSS_LAYER,any,(int16_t)w84,map_x,rise,y0,y1);
    } else scene_render_set_layer_columns(M4_BOSS_LAYER,false,0,map_x,rise,y0,y1);
    /* After the last enemy the world keeps its layer state into the ending (01893E) while the Mission 6 pack is
     * replaced by the credits' (pack 13): the slot 0x38 targets 10C..10E are the Mission 6 pack's, so the swap (and
     * its missing count) only applies with that pack loaded. */
    const scene_stage_t *st=scene_stage();
    m6_layer_palette(m6 && st && st->mission==6u);
}
#endif
static void draw_marco(unsigned bank_id,unsigned frame);
static void draw_window_a(const uint8_t *order,unsigned bank_id,unsigned frame) {
#ifdef MSX_HAS_M3MID
    draw_m3_overlay(false);
#endif
    vehicle_renderer_draw(&game.vehicle,game.camera,game.camera_height,game.vehicle_flash && (game.ticks&2));
    uint16_t z=msx_game_depth(&game);bool player=false,marker=false;
    for (unsigned k=0;k<=game.world.draw_count;k++) {
        const neo_world_draw_t *d=k<game.world.draw_count?&game.world.draws[order[k]]:NULL;
        if (d && (d->attributes&4u)) continue;
        if (!player && (!d || d->z>=z)) {
            player=true;
            for (unsigned i=game.landing.marker_draws;i<game.landing.draw_count;i++) draw_end(&game.landing.draws[i],false);
            draw_marco(bank_id,frame);
        }
        if (player && !marker && (!d || d->z>=0xfffeu)) {
            marker=true;
            for (unsigned i=0;i<game.landing.marker_draws;i++) draw_end(&game.landing.draws[i],false);
        }
        if (d) draw_native(d,false);
    }
}
static void draw_marco(unsigned bank_id,unsigned frame) {
    if (msx_game_ending(&game)) return;   /* the results, the credits and the title have no player */
    /* Riding (0C309C): the vehicle's rider graphic (034F1A) draws the player. */
    if ((game.life.phase!=MARCO_GONE || game.life.final_draw) && game.mount!=MSX_MOUNT_RIDE && !(game.invulnerable && game.life.phase==MARCO_ALIVE && ((game.ticks/3)&1)))
    {
        static neo_anim_draw_t parts[2*MARCO_VISUAL_DRAWS];static unsigned shown,missing;
        neo_anim_draw_t next[2*MARCO_VISUAL_DRAWS];unsigned n=marco_native?marco_visual_draws(&marco,next,2*MARCO_VISUAL_DRAWS):0;
        if (marco_native && game.life.phase!=MARCO_ALIVE) {
            uint16_t bx,by;msx_game_projected(&game,&bx,&by);
            n=marco_death_draw(&game.life,bx,by,game.facing,&next[0])?1u:0u;
        }
        /* A descriptor outside the audited catalog (one run-start pose,
         * 188930, never reached the screen in the captures) keeps the
         * previous pose for that update instead of a blank frame. */
        bool known=n>0;unsigned pose;
        for (unsigned i=0;i<n && known;i++) known=marco_renderer_find(next[i].descriptor,&pose);
        if (known) {for (unsigned i=0;i<n;i++) parts[i]=next[i];shown=n;}
        else if (n && !missing++) debugf("MSX marco descriptor outside the catalog: %06lx\n",(unsigned long)next[0].descriptor);
        n=shown;
        if (n) {
            /* Neo Geo raster rows 16..239 are the screen rows 8..231. */
            /* Dying: each pose's palette slot (POSE flags >> 4: attribute
             * 0x63/0x64/0x65 = +19/+1A/+1B, 0 = +14 = +19) holds what the
             * death put there with 009EA8 (MAME k8d1: 0BEDE0 / 0x51 in
             * banks 72/73; mzd1: 0BEE08 / 0BEDE8; marco-d2: 0BEDE8 twice;
             * w6d2: 0BEDF0). */
            const uint32_t slots[3]={game.life.palette_table,game.life.palette_slot1a,game.life.palette_slot1b};
            /* The mummy (form 3): slots 63/64 hold its two palettes
             * (marco-mz2 palette dumps). The transformation's body
             * (1887E0/1887CC) keeps the player's own palettes: marco-mz2's
             * audit uses them in its first 37 frames (2101..2137, the
             * transformation), the mummy's from the end of it on. */
            bool mummy=game.life.phase==MARCO_ALIVE && game.world.weapon_player.form93==3 && !game.mummy_transform;
            for (unsigned i=0;i<n;i++) {
                unsigned bank=parts[i].attributes>>8,slot=bank==0x64u?1u:bank==0x65u?2u:0u;
                unsigned palette=game.life.phase!=MARCO_ALIVE?marco_renderer_death_palette(slots[slot]):0;
                marco_renderer_draw_native(&parts[i],0,-8,mummy?marco_renderer_mummy_palette(bank==0x64u):palette);
            }
            scene_render_forget_texture();
        } else draw_frame(bank_id,frame,game.x/MSX_UNIT-game.camera,game.y/MSX_UNIT,game.facing<0,false);
    }
}
/* The character chosen at SOLDIER SELECT (msx_character.h): its catalog
 * replaces Marco's in the renderer (the parts preloaded so far are dropped)
 * and its programs go to the visual and the death; the game reads +6E from
 * msx_character_request. False: no pack for it in this cartridge, Marco
 * stays. No RDP work may be pending on Marco's parts. */
static msx_character_pack_t character_pack;
bool actor_select_character(unsigned character) {
    rspq_wait();
    msx_character_use(NULL);msx_character_close(&character_pack);
    marco_renderer_set_character(0);marco_renderer_close();   // any earlier pack and the parts loaded so far go first
    heap_stats_t h0;sys_get_heap_stats(&h0);
    msx_character_idle=msx_audio_idle;   // the pack's read and unpack (~170 ms) feed the AI in pieces
    bool ok=character<MSX_CHARACTERS && marco_renderer_set_character(character);
    msx_character_idle=NULL;
    if (ok && character) {
        uint32_t size=0;const uint8_t *blob=marco_renderer_character_pack(&size);
        ok=msx_character_open(&character_pack,blob,size);
        if (ok) msx_character_use(&character_pack);
    }
    if (!ok) {marco_renderer_set_character(0);character=0;}
    heap_stats_t h1;sys_get_heap_stats(&h1);
    marco_renderer_character_heap(character && h1.used>h0.used?(unsigned)(h1.used-h0.used):0);
    msx_character_request=(uint8_t)character;scene_assets_set_rider(character);   // the Slugnoid pilot's block of the mission packs (version 6)
    debugf("MSX CHARACTER %u %s heap=%u\n",character,ok?"chosen":"(no pack: Marco)",(unsigned)(h1.used>h0.used?h1.used-h0.used:0));
    return ok;
}
static unsigned select_mission,select_stage;
void actor_select_mission(unsigned mission,unsigned stage) {select_mission=mission;select_stage=stage;}
/* The test menu's mission: 01891E's own start of that mission (42F4/42F8,
 * record 0: 1805C in msx_game_begin_stage, the pack load, the entry kind's
 * fade or wipe, MISSION n START, the stage entry record's walk-in or
 * parachute), each earlier stage of it ended by 018F40/018722 first. */
static void selected_mission(void) {
    unsigned m=select_mission,st=select_stage?select_stage:1u;select_mission=0;
    if (m==13u) {
        /* ENDING: the game's end from 01893E (the results 0570A0, the credits, the ranking and the title). */
        debugf("MSX MSELECT enter the ending (01893E)\n");
        msx_game_test_ending(&game);bomb_held_from_menu=true;previous_animation=-1;scene_clock_reset(&simulation_clock);
        return;
    }
    game.flow.mission=(uint16_t)(m-1u);neo_mission_start(&game.flow,(uint16_t)(m-1u));
    for (unsigned s=1;s<st;s++) {
        for (unsigned k=0;k<40 && !game.flow.load && game.flow.state!=NEO_MISSION_PLAYING;k++) neo_mission_update(&game.flow);
        if (neo_mission_ends_after_stage(&game.flow)) break;
        game.flow.end=0;neo_mission_stage_done(&game.flow);
    }
    debugf("MSX MSELECT enter mission %u record %u descriptor %06lX\n",m,(unsigned)game.flow.record_index,(unsigned long)game.flow.descriptor);
    if (game.flow.record_index) game_audio_mission_start();   // 1805C's sound reset, as at the mission's first record
    /* RAM 10C700 as the missions before leave it (0BC548 of the Mission 3
     * camera list: 7FFF; MAME run4 149850), which the menu skipped. */
    if (m>=4u) game.world.ga_flags.limit700=0x7fff;
    if (!enter_mission()) {debugf("MSX MSELECT mission %u not loaded (explicit stop): Mission 1 restarts\n",m);reset_game();}
    bomb_held_from_menu=true;   // R still held from the menu's L+R/Z+R: no bomb until it is released
    previous_animation=-1;scene_clock_reset(&simulation_clock);
}
void actor_draw(surface_t *surface,joypad_inputs_t input) {
    msx_perf_frame_start();
    load_target=&surface;
    /* The diagnostic overlay (L) only on the internal reference cartridge:
     * the release game has no debug HUD (user request). */
    if (msx_reference_invulnerable && input.btn.l && !diagnostics_was_down) {
        diagnostics=!diagnostics;debugf("MSX diagnostics %s\n",diagnostics?"on":"off");
    }
    diagnostics_was_down=input.btn.l;
    int stick_h,stick_v;msx_stick_lever(input.stick_x,input.stick_y,&stick_h,&stick_v);
    int direction=(input.btn.d_right || stick_h>0)-(input.btn.d_left || stick_h<0);
    /* GAME OVER shown until the original hands the machine back to the BIOS:
     * 190 updates after player mode 3 (MAME go1: frames 4578..4957). The
     * ranking/attract that follow are not ported: the mission restarts. */
#if MSX_REFERENCE_START_MISSION>1
    {static bool jumped;
     if (!jumped) {
        jumped=true;game.flow.mission=MSX_REFERENCE_START_MISSION-1;neo_mission_start(&game.flow,MSX_REFERENCE_START_MISSION-1);
        debugf("MSX reference build: start at mission %u (not a release)\n",MSX_REFERENCE_START_MISSION);
        if (!enter_mission()) debugf("MSX mission %u pack not loaded: Mission 1 goes on\n",MSX_REFERENCE_START_MISSION);
        previous_animation=-1;scene_clock_reset(&simulation_clock);
     }}
#endif
    if (select_mission>1) selected_mission();
    if (game.mission_end==MSX_END_DONE) {
        /* 01891E (neo_mission.c) selected the next mission's first stage:
         * its pack is loaded now (docs/MISION2.md "Fase 2"). Without the
         * pack (romfs/missionN.pack missing): explicit stop, Mission 1. */
        debugf("MSX mission end 018846 done (explicit stops=%u): 01891E -> mission %u record %06lX stage %u descriptor %06lX map %06lX script %04X\n",
               game.end_stops,(unsigned)game.flow.mission+1u,(unsigned long)game.flow.record,(unsigned)game.flow.stage,(unsigned long)game.flow.descriptor,
               (unsigned long)neo_mission_map_list(&game.flow),(unsigned)neo_mission_script_entry(&game.flow));
        if (!enter_mission()) {
            debugf("MSX mission %u not loaded (explicit stop): Mission 1 restarts\n",(unsigned)game.flow.mission+1u);
            reset_game();
        }
        previous_animation=-1;scene_clock_reset(&simulation_clock);
    }
    {
        /* The game's ending (gameplay.c): a line at each step, and its end. 0167A0 (the attract demo after the
         * title 0A7FFE) is not ported: the game starts again as after a game over. */
        static uint8_t seen_scene,seen_phase=0xff;static bool seen_results;static unsigned seen_mark;
        const bool results=game.complete && game.mission_end==MSX_END_RESULTS;
        if (results && !seen_results) debugf("MSX ENDING results 0570A0 start (01893E) score=%02x%02x%02x%02x prisoners=%u continues=%u\n",
            game.world.pickup.score[0][0],game.world.pickup.score[0][1],game.world.pickup.score[0][2],game.world.pickup.score[0][3],(unsigned)game.world.ga_flags.tally[0],game.continues);
        ending_pack_wait=false;
        if (results && !seen_results) {
            /* The ending's sprites (the results' dial and frames, the credits, the title) are the pack of mission 0xC
             * (romfs/mission13.pack; its only stage is the credits' 0x2C): loaded here, behind the black screen 018954
             * left, with its stage tables (0189FA loads the stage itself later, enter_mission). */
            leave_mission();
            bool ok=scene_mission_load(13u);
            if (ok) {scene_assets_set_load_idle(load_idle);load_shown_at=TICKS_READ();load_presents=load_gap=0;ok=scene_stage_load(0);load_idle_end();}
            if (ok) {ga_rom_set_extra(scene_stage_rom);neo_world_set_program_extra(scene_stage_program);scene_renderer_stage_changed();}
            else debugf("MSX ENDING pack 13 not loaded: the ending's sprites are not drawn\n");
            previous_animation=-1;scene_clock_reset(&simulation_clock);
        }
        seen_results=results;
        if (game.ending_scene!=seen_scene) {seen_scene=game.ending_scene;debugf("MSX ENDING scene %u ticks=%lu\n",seen_scene,(unsigned long)game.ticks);}
        if (game.credits && (game.credits_phase!=seen_phase || game.credits_mark!=seen_mark)) {
            seen_phase=game.credits_phase;seen_mark=game.credits_mark;
            debugf("MSX ENDING credits phase %u update=%u nodes=%u end nodes=%u stops=%u world stops=%u stray=%u\n",seen_phase,game.credits_mark,neo_world_alive(&game.world),game.end.count,game.end_stops,game.world.unsupported,game.end_mem_stray);
        }
        if (!game.credits) seen_phase=0xff;
        if (game.ending_done) {
            debugf("MSX ENDING credits phase 8 update=%u\n",game.credits_mark);
            debugf("MSX ENDING done: the title 0A7FFE ended (0167A0, the attract demo, is not ported): the game starts again (stops=%u stray=%u at %06lX)\n",game.end_stops,game.end_mem_stray,(unsigned long)game.end_mem_stray_at);
            reset_game();previous_animation=-1;scene_clock_reset(&simulation_clock);
        }
    }
    if (game.stage_load) {
        debugf("MSX stage end (018722) mission %u: next stage %u (exit hooks=%u, script lock releases=%u)\n",(unsigned)game.flow.mission+1u,(unsigned)game.flow.stage,game.stage_exit_hooks,game.stage_lock_releases);
        if (!load_stage()) {debugf("MSX stage %u not loaded (explicit stop): Mission 1 restarts\n",(unsigned)game.flow.stage);reset_game();}
        previous_animation=-1;scene_clock_reset(&simulation_clock);
    }
    if (game.game_over_frames>=MSX_GAME_OVER_UPDATES) {
        debugf("MSX game over: mission restart (continues=%u)\n",game.continues);
        reset_game();previous_animation=-1;scene_clock_reset(&simulation_clock);
    }
    if (!input.btn.r) bomb_held_from_menu=false;
    uint8_t old_weapon=marco_weapons_id(&game.world.weapons,0),old_bombs=marco_weapons_bomb_count(&game.world.weapons,0);
    unsigned old_mounts=game.mounts,old_dismounts=game.dismounts,old_mount_stops=game.mount_stops;
    unsigned old_vehicle_stops=game.world.vehicle_stops,old_weapon_stops=game.weapon_stops,old_grenades=game.grenades,old_grenade_stops=game.grenade_stops,old_served=game.world.pickup.taken;
    unsigned old_hits=game.hits,old_kills=game.kills,old_deaths=game.deaths,old_spawned=game.world.spawned,old_unsupported=game.world.unsupported,old_pickups=game.world.item_pickups;
    bool old_halted=game.world.script.halted;
    int old_checkpoint=game.checkpoint,old_camera=game.camera,old_x=game.x,old_height=game.camera_height;
    unsigned old_progress=neo_camera_progress(&game.world.camera);bool old_region_end=game.region_end,old_backdrop=game.backdrop_after;
    neo_ga_flags_t old_flags=game.world.ga_flags;
    bool old_boss=game.world.boss_active,old_mission=game.mission_complete;uint8_t old_flag606=game.world.flag606,old_phase=game.world.boss_active?neo_boss_phase(&game.world.boss):0;
    unsigned old_boss_unsupported=game.world.boss_unsupported,old_hp=game.world.boss_active?neo_boss_health(&game.world.boss):0;
    int32_t old_lock=game.world.camera_lock;uint8_t old_auto=game.world.camera.auto_mode;
    bool was_complete=game.complete,was_grounded=game.grounded;
    unsigned vehicle_health=game.vehicle.health,wreckage=game.wreckage_cells,vehicle_state=game.vehicle.state;
    /* Reference build: Start in Mission 2 stage 3 and in Mission 3 toggles
     * the test's route planner (gameplay.h, msx_autopilot.h) and in Mission
     * 2 stages 1 and 2 ends the stage: no pause there. */
    bool reference_start=msx_reference_invulnerable && game.in_stage && (game.flow.mission==2u || (game.flow.mission==1u && (game.flow.stage==3u || (game.flow.stage<3u && !game.stage_step))));
    /* The pause 015520 (neo_pause.h). The N64 START is the SELECT of the Neo
     * Geo pad while player 1's panel runs its play routine 0C9650 (where the
     * original does not read START) and while the game is paused; in the
     * continue it stays the original's START. A press waits for the start
     * of an original update (two steps, even ticks). */
    bool can_select=!reference_start && game.hud.panel[0].state==NEO_PANEL_PLAY && !game.awaiting_continue;
    bool start_new=input.btn.start && !pause_start,a_new=input.btn.a && !pause_a,b_new=input.btn.b && !pause_b;
    pause_start=input.btn.start;pause_a=input.btn.a;pause_b=input.btn.b;
    bool select_new=start_new && (pause.owner || can_select);
    if (select_new) {pause_select=true;start_new=false;}
    else if (!pause.owner && !can_select) pause_select=false;
    uint8_t pause_held=(uint8_t)((input.btn.d_up || stick_v>0?1u:0u)|(input.btn.d_down || stick_v<0?2u:0u)|(direction<0?4u:0u)|(direction>0?8u:0u)|
        (input.btn.b?0x10u:0u)|(input.btn.a?0x20u:0u)|(input.btn.r && !bomb_held_from_menu?0x40u:0u));
    bool was_paused=pause.owner!=0,run=true,turn_now=!was_paused && !(game.ticks&1u);
    unsigned pause_steps=0;
    if (was_paused) {
        /* A paused turn waits two vblanks (003AE0); the LSPC goes on counting. */
        pause_steps=simulation_steps();
#ifdef MSX_TESTPAD
        pause_steps=msx_testpad_steps(pause_steps,2);   /* B78: recorded / replayed (src/msx_testpad.c) */
#endif
        for (unsigned k=0;k<pause_steps;k++) neo_lspc_frame(&game.lspc);
        pause_vblanks+=pause_steps;run=false;
    }
    while (turn_now || (!run && pause_vblanks>=2u)) {
        neo_pause_input_t in={(uint8_t)(pause_select?2u:0u),game.flow.pause_off,{game.hud.mode[0],game.hud.mode[1]},{pause_held,0}};
        uint8_t pressed[2]={(uint8_t)(pause_held&~pause_prev),0};
        if (!turn_now) pause_vblanks-=2u;
        turn_now=false;pause_select=false;pause_prev=pause_held;pause_turns++;
        run=neo_pause_turn(&pause,&in,pressed,&game.hud,&game.fade,&game.lspc);
        if (run && was_paused) {
            /* 0156FA: the buttons held and not newly pressed on this turn. */
            msx_game_resume_inputs(&game,(uint8_t)(pause_held&~pressed[0]));
            /* The list head 003918 of the update that follows steps the fade
             * (00698C): the palette of before the pause. gameplay.c steps a
             * fade of its own flows only; none is in flight when 009BD4 left
             * the count at 1 with the pause's offsets. */
            if (game.fade.count==1 && neo_fade_offset(&game.fade,0)!=(int8_t)((uint16_t)game.fade.target[0]>>8)) neo_fade_step(&game.fade);
            pending_a=pending_b=false;a_new=b_new=false;
            scene_clock_reset(&simulation_clock);pause_vblanks=0;   // the paused time is no debt
        }
        if (!run && !was_paused) {pause_count++;pending_a=pending_b=false;pause_vblanks=0;scene_clock_reset(&simulation_clock);}
        if (run!=!was_paused) debugf("MSX PAUSE %s (pauses=%u turns=%u fade=%d lspc=%u)\n",run?"off":"on",pause_count,pause_turns,(int)neo_fade_offset(&game.fade,0),(unsigned)game.lspc.disabled);
        if (run) break;
        was_paused=true;
    }
    struct {bool step,start_edge,a_edge,b_edge;} pf={run,start_new,a_new,b_new};
    if (pf.step) {
    pending_a|=pf.a_edge;pending_b|=pf.b_edge;
    bool start_press=pf.start_edge;
    if (msx_reference_invulnerable && start_press && game.in_stage && ((game.flow.mission==1u && game.flow.stage==3u) || game.flow.mission==2u)) {
        game.pilot.on=!game.pilot.on;start_press=false;debugf("MSX autopilot %s\n",game.pilot.on?"on":"off");
    }
    if (msx_reference_invulnerable && start_press && game.in_stage && game.flow.mission==1u && game.flow.stage<3u && !game.stage_step) {
        msx_game_stage_end(&game);start_press=false;debugf("MSX reference: stage %u ended by Start\n",(unsigned)game.flow.stage);
    }
    game.start_edge|=start_press;game.jump_edge|=pf.a_edge;
    }
    unsigned steps=pf.step?simulation_steps():0;
#ifdef MSX_TESTPAD
    if (pf.step) steps=msx_testpad_steps(steps,1);   /* B78: the host-paced step count, recorded / replayed (src/msx_testpad.c) */
#endif
    /* A SELECT press inside an original update: the update ends first. */
    if (pause_select && steps>(game.ticks&1u)) steps=game.ticks&1u?1u:steps;
    /* At most two steps (one original update) per frame; the vblanks past
     * them are dropped as the original's 003A48 clears 10F009: a slow frame
     * slows the game down and the next frames do not catch up
     * (src/scene_clock.h). */
    for (unsigned step=0;step<steps;step++) {
        uint32_t step_start=TICKS_READ();
        game.aim_up=input.btn.d_up || stick_v>0;
        game.crouch=input.btn.d_down || stick_v<0;
        game.grenade=input.btn.r && !bomb_held_from_menu;   /* bomb (the arcade's C button) */
        game.vehicle_exit=input.btn.c_down;                  /* riding: the exit without attack */
        game.vehicle_attack_exit=input.btn.c_up;             /* riding: the original's A+B exit */
        int pilot_direction=direction;bool pilot_jump=input.btn.a || pending_a;
        msx_game_autopilot(&game,&pilot_direction,&pilot_jump);
#if MSX_TEST_QUICK_END
        {static unsigned updates;
         if (game.flow.mission==0u && game.world_enabled && !game.complete && game.grounded && ++updates==MSX_TEST_QUICK_END) {
             game.world.mission_step=2;game.world.ga_flags.end_kind=4;   /* 018F92's 10C304 of a boss killed by player 1 (MAME runK) */
             debugf("MSX test cartridge: Mission 1 ended now (not a release)\n");
         }}
#endif
        msx_game_update(&game,pilot_direction,pilot_jump,input.btn.b || pending_b);
        if (game.complete && game.mission_end==MSX_END_RESULTS && game.ending_scene==MSX_ENDING_SCENE_RESULTS && !scene_native_descriptor(0x1d9154u)) ending_pack_wait=true;
        /* Dying, lying and the entrance (marco_death.c): the death and
         * entrance programs (0BF298/0BF318/0BF358/0BF3D8, 0BF498) draw;
         * the body/weapon programs restart with the new life. */
        if (game.life.phase==MARCO_DYING && !death_logged) {death_logged=true;debugf("MSX player death kind=%u\n",game.world.hit_kind);}
        if (game.life.phase==MARCO_ALIVE) death_logged=false;
        if (game.life.phase!=MARCO_ALIVE) {marco_visual_reset(&marco);marco_shots=game.shots;marco_grenades=game.grenades;marco_cfires=game.c_fires;marco_knives=game.knife_cuts;}
        /* The players run on through the mission end with no input (their
         * handlers 0C0538 since 018F92): their idle takes the victory. */
        if (!(game.ticks&1)) game.turn_gate=(marco_turn_gate_t){false,false,0};   /* no visual update: no turn */
        if (!(game.ticks&1) && (!game.complete || game.mission_end!=MSX_END_DONE) && game.life.phase==MARCO_ALIVE && game.mount!=MSX_MOUNT_RIDE) {
            /* One original player update: step the body/weapon programs. */
            marco_visual_input_t mi={game.grounded,game.moving,game.crouching,game.aim_up,game.shots!=marco_shots,game.aim_down,
                game.jump_moving,game.facing,0,0,game.world.weapon_player.form93<=3u?game.world.weapon_player.form93:0u,-1,false};
            if (game.hgun.state==MARCO_HGUN_BURST || game.hgun.state==MARCO_HGUN_SWEEP) {
                mi.hgun_program=game.hgun.program;mi.hgun_start=game.hgun.t==1;
            }
            /* The throw (0C47BA: the grenade of this update) and the C's fire
             * state start the upper-body programs of marco_visual.c. */
            mi.thrown=game.grenades!=marco_grenades;marco_grenades=game.grenades;
            /* The R (id 3) runs the C's fire programs too (MAME, --give-rgun:
             * fire state 0C3D9A, weapon program 253A56). */
            mi.cgun=msx_game_c_programs(&game);mi.cgroup=msx_game_fire_group(&game);
            mi.cgun_fire=game.c_fires!=marco_cfires;marco_cfires=game.c_fires;
            mi.knife=game.knife_cuts!=marco_knives;marco_knives=game.knife_cuts;
            mi.hanging=game.descent==MSX_DESCENT_HANG;
            mi.transforming=game.mummy_transform!=0 || game.fat_transform!=0;mi.takeoff=game.mummy_takeoff!=0;
            mi.victory=msx_game_victory(&game);
            msx_game_projected(&game,&mi.x,&mi.y);marco_shots=game.shots;
            marco_visual_step(&marco,&mi);
            game.turn_gate=marco_visual_turn_gate(&marco);   /* B84: read by the next update's fire (gameplay.c) */
#if MSX_DIAG || defined(MSX_TESTPAD)
            /* B84 (read only; test cartridges): the run's turns and stops,
             * and the presses the turn dropped (tools/test_characters_ares.py
             * --run-fire-turn). */
            {static int kind;static unsigned dropped;int k=marco_visual_turn_kind(&marco);
             if (k!=kind && k) debugf("MSX DIAG marco %s facing=%d\n",k==1?"turn":"stop",(int)mi.facing);
             kind=k;
             if (game.turn_blocked!=dropped) {debugf("MSX DIAG turn press dropped count=%u\n",game.turn_blocked);dropped=game.turn_blocked;}}
#endif
#if MSX_DIAG || defined(MSX_TESTPAD)
            /* B83 (read only; test cartridges): an update whose parts draw with two facings
             * (004364 mirrors every pose by the player's +15; the run and
             * fire poses carry no mirror flag of their own). */
            {neo_anim_draw_t d[2*MARCO_VISUAL_DRAWS];unsigned n=marco_visual_draws(&marco,d,2*MARCO_VISUAL_DRAWS),mixed=0;
             for (unsigned i=1;i<n;i++) mixed+=(d[i].attributes&1u)!=(d[0].attributes&1u);
             if (mixed) debugf("MSX DIAG marco facing mixed body=%d weapon=%d facing=%d %06lx/%u %06lx/%u\n",marco.body_role,marco.weapon_role,(int)mi.facing,
                 (unsigned long)d[0].descriptor,(unsigned)(d[0].attributes&1u),(unsigned long)d[n-1].descriptor,(unsigned)(d[n-1].attributes&1u));}
            /* B87 (read only; test cartridges): the pose register, one line
             * whenever the roles or the part counts change: body and weapon
             * role, their draws, the first descriptor of each and how many
             * descriptors are in the catalog. */
            {static int br=-2,wr=-2;static unsigned bc=99,wc=99;
             unsigned nw=marco.weapon_role>=0?marco.weapon_count:0;
             if (marco.body_role!=br || marco.weapon_role!=wr || marco.body_count!=bc || nw!=wc) {
                 neo_anim_draw_t d[2*MARCO_VISUAL_DRAWS];unsigned n=marco_visual_draws(&marco,d,2*MARCO_VISUAL_DRAWS),pose,known=0;
                 for (unsigned i=0;i<n;i++) known+=marco_renderer_find(d[i].descriptor,&pose);
                 debugf("MSX DIAG marco pose body=%d/%u %06lx weapon=%d/%u %06lx known=%u/%u\n",marco.body_role,marco.body_count,
                     marco.body_count?(unsigned long)marco.body_draws[0].descriptor:0ul,marco.weapon_role,nw,nw?(unsigned long)marco.weapon_draws[0].descriptor:0ul,known,n);
                 br=marco.body_role;wr=marco.weapon_role;bc=marco.body_count;wc=nw;}}
            /* B89 (read only; test cartridges): the player's +50 box. */
            {static uint32_t box;if (game.box50!=box) {debugf("MSX DIAG player box %06lx crouching=%d grounded=%d tick=%lu\n",(unsigned long)game.box50,(int)game.crouching,(int)game.grounded,(unsigned long)game.ticks);box=game.box50;}}
#endif
            if (marco.failures!=marco_failures) {debugf("MSX marco program stopped (unrecovered) count=%u\n",marco.failures);marco_failures=marco.failures;msx_diag_stop(MSX_STOP_MARCO,marco.failures,0);}
        }
        pending_a=pending_b=false;
        msx_perf_add(MSX_PERF_STEP,TICKS_READ()-step_start);
    }
    msx_perf_steps(steps);msx_perf_where((unsigned)game.camera,(unsigned)game.flow.stage);msx_perf_mark(MSX_PERF_SIM);
    /* MSX_DIAG: pools, stops and events of this frame's updates (read only). */
    msx_diag_game(&game,(uint16_t)(input.btn.c_left|input.btn.c_right<<1|input.btn.c_up<<2|input.btn.c_down<<3));
    if (pf.step) game_audio_update(&game);   // paused: no sound word is new; the music and the sounds go on, as the Z80 does
    /* A second AI service per frame, between the simulation and the draw:
     * a slow frame (two updates plus a full redraw) no longer drains both
     * buffers before the main loop's service. */
    {uint32_t a0=TICKS_READ();msx_audio_idle();msx_perf_add(MSX_PERF_AUDIO,TICKS_READ()-a0);}
    {static uint8_t panel_state;static unsigned hud_stops;
     if (game.hud.panel[0].state!=panel_state) {
        static const char *const names[]={"play","continue","game over","stopped"};
        panel_state=game.hud.panel[0].state;
        debugf("MSX panel %s (0C9848) timer=%04x continues=%u score=%02x%02x%02x%02x\n",names[panel_state&3],game.hud.continue_timer,game.continues,
            game.world.pickup.score[0][0],game.world.pickup.score[0][1],game.world.pickup.score[0][2],game.world.pickup.score[0][3]);
     }
     if (game.hud.unsupported!=hud_stops) {hud_stops=game.hud.unsupported;debugf("MSX HUD explicit stops=%u\n",hud_stops);}}
    if (game.hits!=old_hits) debugf("MSX enemy hit=%u\n",game.hits);
    if (vehicle_health!=game.vehicle.health) debugf("MSX vehicle health=%u\n",game.vehicle.health);
    if (wreckage!=game.wreckage_cells) debugf("MSX vehicle wreckage=%u\n",game.wreckage_cells);
    if (vehicle_state!=game.vehicle.state && game.vehicle.state==NEO_VEHICLE_WRECK) debugf("MSX vehicle wreck state\n");
    if (!observed_wreck_contact && game.vehicle.active && !game.vehicle.health && game.grounded &&
        game.y==32*MSX_UNIT-game.vehicle.y &&
        game.x>=game.vehicle.x-40*MSX_UNIT && game.x<=game.vehicle.x+40*MSX_UNIT) {
        observed_wreck_contact=true;debugf("MSX player on wreck\n");
    }
    if (game.kills!=old_kills) debugf("MSX defeated=%u\n",game.kills);
    /* Every level-script record the world ran (tools/compare_m2_events.py). */
    for (unsigned i=0;i<game.world.spawn_log_count;i++)
        debugf("MSX script spawn record %06lx constructor %06lx native %u camera %u\n",(unsigned long)game.world.spawn_log[i].record,
            (unsigned long)game.world.spawn_log[i].constructor,(unsigned)game.world.spawn_log[i].created,(unsigned)neo_camera_progress(&game.world.camera));
    game.world.spawn_log_count=0;
    {static unsigned skipped;
     if (game.world.script.skipped!=skipped) {skipped=game.world.script.skipped;if (skipped) debugf("MSX reference: script record of an unported constructor skipped (count=%u) record %06lx constructor %06lx\n",skipped,(unsigned long)game.world.script.skipped_address,(unsigned long)(game.world.script.skipped_entry&0x7fffffffu));}}
    {static unsigned tower_logged;
     if (game.world.tower.drawn<tower_logged) tower_logged=0;
     for (;tower_logged<game.world.tower.drawn;tower_logged++)   /* stage 3 tower: collision and drawing share types[] */
        debugf("MSX tower piece %u type %u camera y=%d\n",tower_logged,game.world.tower.types[tower_logged],game.camera_height);}
    if (game.world.spawned!=old_spawned) debugf("MSX rebel spawned=%u alive=%u camera=%d\n",game.world.spawned,neo_world_alive(&game.world),game.camera);
    if (game.world.script.halted && !old_halted) {
        const neo_script_t *sc=&game.world.script;unsigned pc=sc->halt_address-sc->base;
        debugf("MSX script stopped at %06lx (records beyond are not ported): %02x %02x %02x %02x %02x %02x\n",(unsigned long)sc->halt_address,
            pc<sc->size?sc->code[pc]:0xffu,pc+1u<sc->size?sc->code[pc+1]:0xffu,pc+2u<sc->size?sc->code[pc+2]:0xffu,
            pc+3u<sc->size?sc->code[pc+3]:0xffu,pc+4u<sc->size?sc->code[pc+4]:0xffu,pc+5u<sc->size?sc->code[pc+5]:0xffu);
    }
    if (game.world.unsupported!=old_unsupported && game.world.boss_unsupported==old_boss_unsupported) debugf("MSX world unsupported routine=%05lx soldier line=%lu (%05lx) detail=%08lx\n",(unsigned long)game.world.unsupported_routine,(unsigned long)game.world.unsupported_line,(unsigned long)game.world.unsupported_line,(unsigned long)game.world.unsupported_detail);
    if (game.world.item_pickups!=old_pickups) debugf("MSX item pickup stopped explicitly at %05lx (untranslated)\n",(unsigned long)game.world.item_pickup_routine);
    if (game.world.pickup.taken!=old_served) debugf("MSX item served=%u score=%02x%02x%02x%02x\n",game.world.pickup.taken,
        game.world.pickup.score[0][0],game.world.pickup.score[0][1],game.world.pickup.score[0][2],game.world.pickup.score[0][3]);
    {
        /* Life bar (B42): absorbed hits and food refills. */
        static unsigned seen_absorbed,seen_refills;
        if (game.lifebar_absorbed!=seen_absorbed || game.lifebar_refills!=seen_refills) {
            seen_absorbed=game.lifebar_absorbed;seen_refills=game.lifebar_refills;
            debugf("MSX LIFEBAR hits=%u absorbed=%u refills=%u\n",game.life_hits,seen_absorbed,seen_refills);
        }
    }
    {
        /* Items by kind (neo_item.c counters): a line when one changes. */
        static uint16_t seen[3][NEO_ITEM_KINDS];
        const neo_pickup_env_t *pk=&game.world.pickup;
        for (unsigned k=0;k<NEO_ITEM_KINDS;k++)
            if (pk->item_created[k]!=seen[0][k] || pk->item_external[k]!=seen[1][k] || pk->item_taken[k]!=seen[2][k]) {
                seen[0][k]=pk->item_created[k];seen[1][k]=pk->item_external[k];seen[2][k]=pk->item_taken[k];
                debugf("MSX item kind %02x created=%u external=%u taken=%u\n",k,seen[0][k],seen[1][k],seen[2][k]);
            }
    }
    if (marco_weapons_id(&game.world.weapons,0)!=old_weapon) debugf("MSX weapon id=%x rounds=%u\n",marco_weapons_id(&game.world.weapons,0),marco_weapons_rounds(&game.world.weapons,0));
    if (marco_weapons_bomb_count(&game.world.weapons,0)!=old_bombs) debugf("MSX bombs=%u\n",marco_weapons_bomb_count(&game.world.weapons,0));
    if (game.weapon_stops!=old_weapon_stops && !old_weapon_stops) debugf("MSX weapon shot stopped explicitly: constructor %05lx not ported (pistol bullet fired)\n",(unsigned long)game.weapon_stop_constructor);
    if (game.world.vehicle_stops!=old_vehicle_stops) debugf("MSX vehicle stopped explicitly: script spawn %05lx not ported (not created)\n",(unsigned long)game.world.vehicle_stop_constructor);
    if (game.grenades!=old_grenades) debugf("MSX grenade thrown count=%u\n",game.grenades);
    {static unsigned old_class0;if (game.world.class0_hits!=old_class0) {old_class0=game.world.class0_hits;debugf("MSX vehicle hit (class-0 row, B69) count=%u mount=%d\n",old_class0,(int)game.mount);}}
    /* B69: the P1 vehicle slot (10C608: word +00 the vehicle's node, +18
     * its health, +21 the kind) and that node: a line when its routine, the
     * health or the HUD gauge (+7C shown / +7E target, 0C9B94) changes, and
     * the first changes of its palette handle +14 after a health drop (the
     * flicker). */
    {static uint32_t vr;static uint16_t vh=0xffffu,vgs,vgt;static uint8_t v14;static unsigned flicker;static bool armed;
     const uint8_t *sb=game.world.vslots.slot[0].b;uint16_t nw=(uint16_t)(sb[0]<<8|sb[1]);
     if ((nw&0x8000u) && (nw&0x7fffu)<NEO_WORLD_GACTORS) {
        const neo_gactor_t *v=&game.world.gactors[nw&0x7fffu];
        uint32_t r=ga_l(v,0);uint16_t h=(uint16_t)(sb[0x18]<<8|sb[0x19]);
        uint16_t gs=game.hud.panel[0].f7c,gt=game.hud.panel[0].f7e;
        if (vh!=0xffffu && h<vh) armed=true;
        if (armed && ga_b(v,0x14)!=v14 && flicker<8u) {flicker++;debugf("MSX vehicle flicker palette=%u count=%u\n",ga_b(v,0x14),flicker);}
        if (r!=vr || h!=vh || gs!=vgs || gt!=vgt)
            debugf("MSX vehicle state routine=%06lx health=%u kind=%u gauge=%u/%u 5a=%02x 5f=%02x\n",(unsigned long)r,h,sb[0x21],gs,gt,ga_b(v,0x5a),ga_b(v,0x5f));
        vr=r;vh=h;vgs=gs;vgt=gt;v14=ga_b(v,0x14);
     } else {
        vr=0;vh=0xffffu;armed=false;flicker=0;
        /* A rideable vehicle waiting for its rider (Camel 0345E0, SV-001
         * 092B0E / 093D76, Slugnoid 096A60 / 096BA6): its projected +3C/+40
         * against the P1 node's, twice a second (tools/test_vehicle_damage_ares.py
         * steers by it); the crank 095D6E of Mission 5 on its own line. */
        if (!(game.ticks%30u)) for (unsigned i=0,seen=0;i<NEO_WORLD_GACTORS;i++) {
            const neo_gactor_t *v=&game.world.gactors[i];uint32_t r=v->active?ga_l(v,0):0;
            bool crank=r==0x95d6eu;
            if (!crank && (seen || (r!=0x345e0u && r!=0x92b0eu && r!=0x93d76u && r!=0x96a60u && r!=0x96ba6u))) continue;
            const uint8_t *pn=game.world.player_node[0];
            debugf("MSX %s waiting routine=%06lx dx=%d dy=%d\n",crank?"crank":"vehicle",(unsigned long)r,(int)(int16_t)(ga_w(v,0x3c)-(uint16_t)(pn[0x3c]<<8|pn[0x3d])),(int)(int16_t)(ga_w(v,0x40)-(uint16_t)(pn[0x40]<<8|pn[0x41])));
            if (!crank) seen=1;
        }
     }}
    /* B82: the riders the vehicles draw (Camel 034F96 table +72, Slugnoid
     * pilot 097886 +72, Mission 3 vehicle pilot 0AD2FC +78, the SV-001's
     * climb 095580) with the character they took from
     * the player's +6E (0AA760) and their palette: a line when one appears
     * or changes (tools/test_vehicle_rider_ares.py). */
    {static uint32_t last_rider[3];
     for (unsigned i=0;i<NEO_WORLD_GACTORS;i++) {
        const neo_gactor_t *v=&game.world.gactors[i];uint32_t r=v->active?ga_l(v,0):0;uint32_t t;uint16_t c;
        if (r==0x34f96u || r==0x97886u) {t=ga_l(v,0x72);c=ga_w(v,0x70);}
        else if (r==0xad2fcu) {t=ga_l(v,0x78);c=ga_w(v,0x70);}
        else if (r==0x95580u) {t=0;c=0xffffu;}
        else continue;
        uint32_t key[3]={r,t,(uint32_t)c<<16|v->palette[0]};
        if (memcmp(key,last_rider,sizeof(key))) {memcpy(last_rider,key,sizeof(key));
            debugf("MSX vehicle rider routine=%06lx table=%06lx character=%d palette=%03X player6e=%u\n",(unsigned long)r,(unsigned long)t,c==0xffffu?-1:(int)c,v->palette[0],game.world.player_node[0][0x6f]);}
        break;
     }}
    if (game.mounts!=old_mounts) debugf("MSX player mounted vehicle kind=%u (0C3078) count=%u\n",game.world.vslots.slot[0].b[0x21],game.mounts);
    if (game.dismounts!=old_dismounts) debugf("MSX player left vehicle kind=%u (0C30F0) count=%u\n",game.world.vslots.slot[0].b[0x1d],game.dismounts);
    if (game.mount_stops!=old_mount_stops) debugf("MSX mounted player stopped explicitly at %06lx (untranslated)\n",(unsigned long)game.mount_stop);
    if (game.grenade_stops!=old_grenade_stops) debugf("MSX bomb type %u stopped explicitly (0C4756 entry not ported)\n",game.world.weapons.b[10]);
#ifdef MSX_TESTPAD
    if (native_drawn_385) {debugf("MSX DIAG native palette 385 drawn=%u last=%06lX\n",native_drawn_385,(unsigned long)native_drawn_385_tag);native_drawn_385=0;}
#endif
    if (native_missing_descriptor || native_missing_palette) {
        debugf("MSX native draw missing descriptor=%u palette=%u last=%06lX palette_id=%03X\n",native_missing_descriptor,native_missing_palette,(unsigned long)native_missing_tag,native_missing_palette_id);
        native_missing_descriptor=native_missing_palette=0;
    }
#ifdef MSX_HAS_M3MID
    if (m4_layer_unsupported) {debugf("MSX boss layer 10D7B6: %u columns not drawn (map outside 02225E..+15, height > 32 or split rows)\n",m4_layer_unsupported);m4_layer_unsupported=0;}
    {static uint32_t m4_map;static unsigned m4_patches;
     if (game.world.m4layer_map!=m4_map || game.world.m4patch_count!=m4_patches) {
        m4_map=game.world.m4layer_map;m4_patches=game.world.m4patch_count;
        debugf("MSX boss layer 10D7B6 map=%06lX patches=%u\n",(unsigned long)m4_map,m4_patches);
     }}
    /* The boss body 02267E for the test pad (tools/test_mission4_ares.py faces it): its projected x / y (+3C / +40), health
     * +4E, lost parts +8F and phase +8A, with the player's screen x; every 30 updates while it lives. */
    {static unsigned m4_body_at;
     if (game.world.m4layer_used && game.ticks-m4_body_at>=30u) {
        for (unsigned i=0;i<NEO_WORLD_GACTORS;i++) {
            const neo_gactor_t *g=&game.world.gactors[i];uint32_t r=g->active?ga_l(g,0):0;
            if (r<0x22872u || r>=0x22cb6u) continue;
            m4_body_at=game.ticks;
            debugf("MSX boss body %06lX x=%d y=%d health=%u lost=%02X phase=%u player=%d,%d\n",(unsigned long)r,(int16_t)ga_w(g,0x3c),(int16_t)ga_w(g,0x40),
                ga_w(g,0x4e),ga_b(g,0x8f),ga_b(g,0x8a),game.x/MSX_UNIT-game.camera,game.y/MSX_UNIT);
            break;
        }
     }}
    if (m3_overlay_missing) {debugf("MSX mid-boss layer 10E8C6: %u blocks without a frame or palette\n",m3_overlay_missing);m3_overlay_missing=0;}
    {static uint16_t m6_pal_was;uint16_t now=game.world.slot38_target;
     if (now!=m6_pal_was) {debugf("MSX M6 layer slot 38 target=%X weight=%u\n",now,game.world.slot38_weight);m6_pal_was=now;}
     if (m6_slot38_missing) {debugf("MSX M6 layer slot 38: native draw missing (%u frames without the palette of the target)\n",m6_slot38_missing);m6_slot38_missing=0;}}
    {static uint32_t m3_map;static unsigned m3_patches;
     if (game.world.m3layer_map!=m3_map || game.world.m3patch_count!=m3_patches) {
        m3_map=game.world.m3layer_map;m3_patches=game.world.m3patch_count;
        debugf("MSX mid-boss layer 10E8C6 map=%06lX patches=%u\n",(unsigned long)m3_map,m3_patches);
     }}
#endif
    if (game.deaths!=old_deaths) debugf("MSX respawn checkpoint=%d\n",game.checkpoint);
    if (game.checkpoint!=old_checkpoint) debugf("MSX checkpoint=%d\n",game.checkpoint);
    if (!old_camera && game.camera) debugf("MSX camera moving\n");
    if (game.camera_height!=old_height && (game.camera_height==MSX_CAMERA_RISE_MAX || game.camera_height==32))
        debugf("MSX camera raised=%d height=%d\n",game.camera,game.camera_height);
    if (game.world.camera_native && neo_camera_progress(&game.world.camera)!=old_progress && !(neo_camera_progress(&game.world.camera)%64))
        debugf("MSX camera progress=%u x=%d height=%d\n",neo_camera_progress(&game.world.camera),game.camera,game.camera_height);
    if (game.region_end && !old_region_end) debugf("MSX region end passed camera=%d\n",game.camera);
#if MSX_DIAG
    {   /* B53: the pistol's up shots (gameplay.c up_shots) and their native
         * bullets 01B782 (neo_bullet.c): built, out through the screen's
         * vertical cull, other ends; with the camera's height. */
        static unsigned seen;
        if (game.up_shots!=seen && (game.up_shots<8u || !(game.up_shots%16u))) {
            seen=game.up_shots;
            debugf("MSX up shots=%u born=%u culled=%u other=%u stage=%u camera x=%d y=%d\n",game.up_shots,neo_bullet_up_diag.born,neo_bullet_up_diag.top,
                neo_bullet_up_diag.other,(unsigned)game.flow.stage,game.camera,game.camera_height);
        }
    }
#endif
    if (!game.in_stage) {   /* Mission 1 (no stage line): the update count, the clock of the ares tests' pads (tools/ares_clock.py) */
        static unsigned last_clock;
        if (game.ticks-last_clock>=120) {last_clock=game.ticks;debugf("MSX clock ticks=%u\n",(unsigned)game.ticks);}
    }
    if (game.in_stage) {   /* mission pack stage: camera, player and coverage */
        static unsigned last;static int seen_camera=-1,seen_height=-99999;
        if (game.ticks-last>=120 || (game.camera/64!=seen_camera/64) || (game.camera_height/32!=seen_height/32)) {
            last=game.ticks;seen_camera=game.camera;seen_height=game.camera_height;
            debugf("MSX stage %u camera x=%d y=%d progress=%u mode=%u player x=%d y=%d grounded=%u unknown cells read=%u camera events unsupported=%u pit deaths=%u rescues=%u walls=%u pushes=%u kernel landings=%u ground=%u train on=%u mode=%u x=%ld own=%u groups=%u,%u,%u,%u ticks=%u\n",
                (unsigned)game.flow.stage,game.camera,game.camera_height,neo_camera_progress(&game.world.camera),game.world.camera.mode,
                game.x/MSX_UNIT,game.y/MSX_UNIT,game.grounded,neo_collision_unknown_reads(),game.world.camera.unsupported,game.pit_deaths,game.pit_rescues,game.wall_stops,game.solid_pushes,game.kernel_landings,game.kernel_ground_steps,
                game.world.train.on,game.world.train.mode,(long)(game.world.train.x>>16),game.world.camera.layer_flags[1]&1u,
                game.world.script.groups[0],game.world.script.groups[1],game.world.script.groups[2],game.world.script.groups[3],(unsigned)game.ticks);
#if MSX_DIAG
            /* B48: what holds the player up (ride object, air ticks, vy) and
             * the dynamic collision objects (slot: owner, position, map). */
            {const neo_kscene_t *k=&game.world.kernel;char line[256];int n=snprintf(line,sizeof(line),"MSX player support: phase=%d inv=%u walk_in=%ld pilot=%u/%u mummy=%u/%u/%u/%u form93=%u moving=%u ride=%u air_ticks=%u vy=%ld dyn",
                (int)game.life.phase,game.invulnerable,(long)(game.walk_in_x/MSX_UNIT),game.pilot.on,game.pilot.why,game.mummy_transform,game.mummy_guard,game.mummy_takeoff,game.mummy_landing,
                game.world.weapon_player.form93,game.moving,game.ride,game.air_ticks,(long)game.velocity_y);
             for (unsigned i=0;i<NEO_KDYN_COUNT && n<(int)sizeof(line)-40;i++) {
                const neo_kdyn_t *d=&k->dyn[i];if (!d->map) continue;
                const neo_world_dyn_t *o=&game.world.dyn[i];
                n+=snprintf(line+n,sizeof(line)-n," [%u:%06lx %ld,%ld %dx%d]",i,o->used?(unsigned long)ga_l(&game.world.gactors[o->owner],0):0ul,
                    (long)(((int64_t)d->pos.x-k->terrain.x)>>16),(long)(((int64_t)d->pos.y-k->terrain.y)>>16),d->map[2],(int)d->map[3]+1);
             }
             debugf("%s\n",line);
             /* B48: the Mission 2 rebels 0613CA.. (mummies) and their decision fields. */
             n=snprintf(line,sizeof(line),"MSX rebels:");
             for (unsigned i=0;i<NEO_WORLD_GACTORS && n<(int)sizeof(line)-70;i++) {
                const neo_gactor_t *r=&game.world.gactors[i];uint32_t rt=ga_l(r,0);
                if (!r->active || rt<0x613cau || rt>0x62634u) continue;
                n+=snprintf(line+n,sizeof(line)-n," [%05lx x%d +6e%04x +84 %d +8a %d +8c %d +8e %d +94 %d +96 %02x +9a %02x +9c %02x]",(unsigned long)rt,(int16_t)ga_w(r,0x3c),ga_w(r,0x6e),
                    (int16_t)ga_w(r,0x84),(int16_t)ga_w(r,0x8a),(int16_t)ga_w(r,0x8c),(int16_t)ga_w(r,0x8e),(int16_t)ga_w(r,0x94),ga_b(r,0x96),ga_b(r,0x9a),ga_b(r,0x9c));
             }
             debugf("%s\n",line);}
#endif
        }
    }
#if MSX_DIAG
    /* B54: the Mission 2 creatures 080170.. (neo_m2creature.c) as they appear and go. */
    {static unsigned last_creatures;unsigned c=0;
     for (unsigned i=0;i<NEO_WORLD_GACTORS;i++) {const neo_gactor_t *r=&game.world.gactors[i];uint32_t rt=ga_l(r,0);if (r->active && rt>=0x80170u && rt<=0x822b2u) c++;}
     if (c!=last_creatures) {debugf("MSX creatures 080170: %u camera=%d\n",c,game.camera);last_creatures=c;}}
#endif
    if (game.world.camera_lock!=old_lock) debugf("MSX camera stop=%ld progress=%u\n",(long)game.world.camera_lock,neo_camera_progress(&game.world.camera));
    if (game.world.camera.auto_mode!=old_auto) debugf("MSX camera autoscroll=%u progress=%u\n",game.world.camera.auto_mode,neo_camera_progress(&game.world.camera));
    if (game.world.boss_active && !old_boss) debugf("MSX boss spawned camera=%d\n",game.camera);
    if (game.world.flag606!=old_flag606) debugf("MSX boss start signal 10C606=%02x camera=%d\n",game.world.flag606,game.camera);
    if (game.world.boss_active) {
        uint8_t phase=neo_boss_phase(&game.world.boss);unsigned hp=neo_boss_health(&game.world.boss);
        if (phase!=old_phase || hp/1000!=old_hp/1000) debugf("MSX boss phase=%u hp=%u hits=%u\n",phase,hp,game.world.boss_hits);
    }
    if (game.world.boss_unsupported!=old_boss_unsupported) debugf("MSX boss stopped node routine=%05lx label=%05lx\n",(unsigned long)game.world.boss_unsupported_routine,(unsigned long)game.world.boss_unsupported_label);
    if (game.mission_complete && !old_mission) debugf("MSX mission complete signal (018F92) camera=%d\n",game.camera);
    if (game.world.ga_flags.m6_exit!=old_flags.m6_exit) debugf("MSX stage 2 end signal 10C716=%u camera=%d\n",game.world.ga_flags.m6_exit,game.camera);   /* 0BE8A2 / 0BE8F6 */
    if (game.world.ga_flags.dome_signal && !old_flags.dome_signal) debugf("MSX domes signal 05486A group=%u camera=%d\n",game.world.ga_flags.dome_group,game.camera);
    if (game.world.ga_flags.player_handlers!=old_flags.player_handlers) debugf("MSX player handlers=%s camera=%d\n",game.world.ga_flags.player_handlers==4u?"0BBF0E":game.world.ga_flags.player_handlers?"054B18":"restored",game.camera);
    if (game.world.ga_flags.barrel_patched && !old_flags.barrel_patched) debugf("MSX shop destroyed (0B6882 patch) camera=%d\n",game.camera);
    {   /* Armoured vehicle 087E36 of the 1304 stop: standing (+5F bit 7 clear) or not. */
        static bool armored_standing;bool standing=false;
        for (unsigned i=0;i<NEO_WORLD_GACTORS;i++) {
            const neo_gactor_t *a=&game.world.gactors[i];uint32_t r=ga_l(a,0);
            if (a->active && neo_armored_vehicle(r) && !(ga_b(a,0x5f)&0x80u)) standing=true;
        }
        if (standing && !armored_standing) debugf("MSX armoured vehicle 087E36 camera=%d\n",game.camera);
        if (!standing && armored_standing) debugf("MSX armoured vehicle destroyed camera=%d\n",game.camera);
        armored_standing=standing;
    }
    if (game.world.ga_flags.collapsed && !old_flags.collapsed) debugf("MSX domed building collapsed (0B58CC) camera=%d height=%d\n",game.camera,game.camera_height);
    if (game.backdrop_after && !old_backdrop) debugf("MSX backdrop palette 0B56CA camera=%d\n",game.camera);
    if (msx_layer_visible(2,game.camera) && !msx_layer_visible(2,old_camera)) debugf("MSX middle bank full speed=%d\n",game.camera);
    if (old_x<596*MSX_UNIT && game.x>=596*MSX_UNIT) debugf("MSX first roof x=%d\n",game.x/MSX_UNIT);
    if (!was_complete && game.complete) debugf("MSX mission complete camera=%d x=%d\n",game.camera,game.x);
    {   /* Prisoner tally 0308C0 (neo_tally.c): start and end. */
        static uint8_t seen_end;static uint16_t rescued_at_start;
        if (game.mission_end!=seen_end) {
            if (game.mission_end==MSX_END_TALLY) {
                rescued_at_start=game.end_ram.rescued[0];
                debugf("MSX prisoner tally started (0308C0 prisoners=%u special=%u/%u)\n",rescued_at_start,game.end_ram.special[0][0],game.end_ram.special[0][1]);
            } else if (seen_end==MSX_END_TALLY) {
                const uint8_t *sc=game.world.pickup.score[0];
                debugf("MSX prisoner tally done (counted=%u left=%u score=%02x%02x%02x%02x nodes=%u stops=%u text stops=%u)\n",
                    rescued_at_start,game.end_ram.rescued[0],sc[0],sc[1],sc[2],sc[3],game.end.spawned,game.end.unsupported,game.end_ram.unsupported_text);
            }
            seen_end=game.mission_end;
        }
    }
    {   /* Stage entry (gameplay.c, stage_entry_step): the exit kind's fade-in
         * done when the stage loop 01860A starts; its letters. */
        static bool entering;
        bool now=game.in_stage && (game.flow.state==NEO_MISSION_STAGE_ENTRY || game.flow.state==NEO_MISSION_STAGE_EXIT);
        if (entering && !now && game.in_stage)
            debugf("MSX stage fade-in done: stage loop 01860A after %u updates (fade started at update %u, offset %d)%s\n",game.entry_updates,game.entry_fade_updates,
                (int)neo_fade_offset(&game.fade,0),game.entry_letters?"; MSX mission start letters 0607DE":"");
        entering=now;
    }
    {   /* MISSION COMPLETE letters: all arrived (root +61 = 0x11, 060974). */
        static bool logged;
        if (game.mission_end!=MSX_END_LETTERS) logged=false;
        else if (!logged && game.end.count && ga_l(&neo_end_nodes(&game.end)[game.end.order[0]],0)==0x609a4) {
            logged=true;debugf("MSX mission end letters arrived (06090A nodes=%u draws=%u stops=%u)\n",game.end.spawned,game.end.draw_count,game.end.unsupported);
        }
    }
    if (was_grounded && !game.grounded) debugf("MSX jump\n");
    if (!was_grounded && game.grounded) debugf("MSX landed height=%d\n",game.y/MSX_UNIT);
    int animation=msx_game_animation(&game);
    if (animation!=previous_animation) animation_started=game.ticks;
    if (animation!=previous_animation && animation==MSX_RUN_JUMP) debugf("MSX run-jump\n");
    if (animation!=previous_animation && animation==MSX_RUN_FIRE) debugf("MSX run-fire\n");
    previous_animation=animation;
    unsigned bank_id=animation>=MSX_RUN_JUMP?SCENE_MOTION:animation>=MSX_FIRE?SCENE_ACTIONS:SCENE_BASE;
    const scene_bank_t *bank=scene_bank(bank_id);
    bool second=animation==MSX_RUN || animation==MSX_JUMP || animation==MSX_RUN_FIRE;
    unsigned count=second?bank->second:bank->first,sample;
    if (animation==MSX_JUMP || animation==MSX_RUN_JUMP) {
        sample=game.air_ticks/bank->interval;if (sample>=count) sample=count-1;
    } else if (animation==MSX_FIRE) sample=(game.shot_age/bank->interval)%count;
    else sample=((game.ticks-animation_started)/bank->interval)%count;
    unsigned frame=sample+(second?bank->first:0);
    // Keep imminent frame transitions requested ahead of the draw deadline.
    for (unsigned next=0;next<3;next++)
        scene_request_image(scene_frame(bank_id,(sample+next)%count+(second?bank->first:0)),3);
    scene_request_image(scene_frame(SCENE_PROJECTILES,0),3);
#ifdef MSX_HAS_M3MID
    draw_m3_overlay(true);
#endif
    for (unsigned i=0;i<game.world.draw_count;i++) draw_native(&game.world.draws[i],true);
    for (unsigned i=0;i<game.end.draw_count;i++) draw_end(&game.end.draws[i],true);
    for (unsigned i=0;i<game.continue_sprites.draw_count;i++) draw_end(&game.continue_sprites.draws[i],true);
    for (unsigned i=0;i<game.landing.draw_count;i++) draw_end(&game.landing.draws[i],true);
    if (game.world.boss_active) scene_prefetch_boss();
    scene_prefetch_ahead(game.camera);
    scene_service();
#if MSX_RETRO25D
    retro_frame_t effects={.camera={game.camera,-game.camera_height,0,320},.tick=game.ticks};
    effects.shadows[effects.shadow_count++]=(retro_shadow_t){(float)game.x/MSX_UNIT,192.0f+(float)game.y/MSX_UNIT,depth_support_y(),12};
    // Contact shadow per drawn rebel soldier: feet at its draw origin
    // (projected words, camera height excluded: shadows use world space).
    for (unsigned i=0;i<game.world.draw_count;i++) if (game.world.draws[i].kind==NEO_WORLD_SOLDIER) {
        const neo_world_draw_t *d=&game.world.draws[i];
        float feet=(float)(MSX_SCREEN_BASE_Y-((int)(int16_t)d->y-MSX_PROJECTED_BASE_Y));
        retro_frame_add_shadow(&effects,retro_actor_shadow((float)(game.camera+(int16_t)d->x),feet,feet,10));
    }
    if (game.shooting && game.shot_age<3) effects.lights[effects.light_count++]=(retro_light_t){
        {(float)game.x/MSX_UNIT+game.facing*24,168.0f+(float)game.y/MSX_UNIT,-18},{255,174,72},72,1.0f-(float)game.shot_age/3};
    // Vehicle shadow, impact/explosion light pulses and fog focus (render-only).
    retro_events_frame(&depth_events,&game,&effects);
    scene_render_depth_frame(&effects);
#endif
    msx_perf_mark(MSX_PERF_PREP);
    load_target=NULL;
    scene_render_begin(surface);msx_perf_mark(MSX_PERF_BEGIN);
    scene_render_set_fade(neo_fade_offset(&game.fade,0),neo_fade_offset(&game.fade,1),neo_fade_offset(&game.fade,2));
    scene_render_set_collapse(game.world.ga_flags.collapsed!=0,game.world.ga_flags.flash!=0);
    scene_render_set_patch(game.world.ga_flags.barrel_patched!=0);
    scene_render_set_map_patches((const uint32_t (*)[2])game.world.map_patch,game.world.map_patch_cols,game.world.map_patches);
    scene_render_set_tower(game.world.tower.types,game.world.tower.drawn);
    /* Mission 4 (pack layer 3 = 10C72E): the camera passes the end of 0E6DA8
     * (block 344) on the boss's road, where the ring repeats. */
    {int end=game.in_stage && game.flow.mission==3u?neo_world_terrain_end(&game.world):-1;scene_render_set_terrain_wrap(3,end>0?16*end:0);}
    {   /* Mission 3 train 10D7B6 (MISSION3_DEBUG.md G24): its 32 sprites
         * show the ring of neo_train.c, sprite k at +84 + 16 k (0C75EE; +84 =
         * the +14 word, 0C75B2): local column +36 + k at 16 (+36 + k) + +84,
         * each with the map column it was loaded with. */
        const neo_train_t *t=&game.world.train;int16_t map_x[32];
        for (unsigned k=0;k<32;k++) {int16_t m=t->ring[(unsigned)(t->o36+(int)k)&31u];map_x[k]=m==NEO_TRAIN_EMPTY?INT16_MIN:(int16_t)(16*m);}
        scene_render_set_layer_ring(1,t->on,(int16_t)(uint16_t)(16*t->o36+neo_layer_word(t->x)),(unsigned)t->o36&31u,map_x);
    }
    {   /* Mission 3 sky (MISSION3_DEBUG.md G2/G24): from progress 0x140 the
         * layer 10E83E has no map; 0B8EDC copies picture neo_train_sky into
         * ring columns 0..31 (0C714E, d4 = 0), so sprite k shows picture
         * column k at +84 + 16 k modulo 512, +84 the word of its +14
         * (neo_train.c sky_x, 0C6F9E with its factor 0x40). The pictures exist
         * only as pre-rendered columns of layer 0 at MSX_SKY_TEMPLATE_X +
         * 1024 k, their first 352 px again at + 512 (tools/prerender_stage.py
         * sky_cells): screen x shows picture x (x - +84) mod 512. */
        enum { MSX_SKY_TEMPLATE_X=0x6000 };
        bool sky=game.world.train.on && game.world.stage_camera_base==0x0B8968u && neo_camera_progress(&game.world.camera)>=0x140u;
        int v=(-(int)neo_layer_word(game.world.train.sky_x))&511;
        scene_render_set_layer_offset(0,sky,MSX_SKY_TEMPLATE_X+1024*(int)neo_train_sky(&game.world.train)+v);
        /* Mission 4 on (docs/MISION4.md): a pack layer whose rule never
         * draws (tools/pack_mission.py rom_native_rules) is drawn at its
         * layer object's own +14/+18 (neo_layers_*: the camera list's
         * factors and op 0x44): map x = screen x - +14, screen row = map y
         * + 256 - +18 (+ 8 on the model's layers 0/1, scene_layer_rise); a
         * 32-column picture (op 0x48) repeats every 512 px from its base. */
        const scene_stage_t *st=scene_stage();const neo_layer_t *l=&game.world.layers[NEO_LAYER_SKY];
        bool own=st && !sky && st->rules[0].visible_min>st->rules[0].visible_max && l->map;
        if (own) {
            int off=-(int)neo_layer_word(l->x);
            if (l->ring) off=(int)l->ring_base+((off-(int)l->ring_base)&511);
            /* Mission 6 on (docs/MISION6.md): the maps a list loads in turn
             * into 10E83E without rebasing it (0BCA00: 0BC712, 0BC728 at
             * progress 1056, 0BC73E at 2320) overlap in the layer's x, so the
             * pack keeps the n-th load at the x page 0x2000 n
             * (tools/export_stage_rom.py LOAD_PAGE). */
            else if (st->mission>=6u && l->loads>1u) off+=0x2000*(int)(l->loads-1u);
            scene_render_set_layer_offset(0,true,off);
        }
        scene_render_set_layer_rise(0,own,256-(int)neo_layer_word(l->y)+8);
        /* Mission 5 on (docs/MISION5.md): the same for the object 10D7B6
         * (stage 016E2E: factors 0xC0 / 0 from op 0x1C; the model's layer 2
         * while 10E8C6 has no map, layer 1 otherwise, tools/pack_mission.py
         * rom_native_rules). Its 32-column map repeats every 512 px in the
         * pack (tools/export_stage_rom.py). */
        const neo_layer_t *mid=&game.world.layers[NEO_LAYER_MID];
        unsigned ml=game.world.layers[NEO_LAYER_OBJ4].map?1u:2u;
        bool mid_own=st && st->mission>=5u && st->rules[ml].visible_min>st->rules[ml].visible_max && mid->map;
        for (unsigned p=1;p<3;p++) {
            bool on=mid_own && p==ml;
            scene_render_set_layer_offset(p,on,on?-(int)neo_layer_word(mid->x):0);
            scene_render_set_layer_rise(p,on,256-(int)neo_layer_word(mid->y)+(p<2?8:0));
        }
#ifdef MSX_HAS_M3MID
        m4_boss_layer();
#endif
        /* The ending's screens with maps (docs/MISION6.md "Fondos del final"): the last screen (list 017EE6: 10C72E)
         * and the title's logo (list 0A7F02: 10E83E, 10D7B6, 10C72E) are x pages of the credits' stage in the pack of
         * mission 0xC (tools/export_ending_layers.py); their layer objects stay at the root (op 0x14, factors 0), so
         * a layer shows its page as it is. No other screen of the ending has a map. */
        int page=-1;
        if (st && st->mission==13u && msx_game_ending(&game))
            page=game.ending_scene==MSX_ENDING_SCENE_PEACE?0x2000:game.ending_scene==MSX_ENDING_SCENE_TITLE_LOGO?0x4000:-1;
        if (page>=0) for (unsigned p=0;p<4;p++) {scene_render_set_layer_offset(p,true,page);scene_render_set_layer_rise(p,true,p<2?8:0);}
        else {scene_render_set_layer_offset(3,false,0);scene_render_set_layer_rise(3,false,0);}
        ending_layers=page>=0;
        /* The title's list loads the fix slots 6 and 7 with the palettes 0x174 and 0x890 (op 0x0C, 0A7D7E): the
         * colours of its texts (0A863C). */
        static bool title_fix;
        const bool logo=page==0x4000;
        if (logo || title_fix) {
            /* These two slots are inside the fade (T1, palette RAM 73380: both whitened with the layers' slots, while
             * the slots 0..4 keep their colours), so they follow it frame by frame. */
            static const uint16_t slot_palette[2][2]={{6,0x174},{7,0x890}};
            for (unsigned k=0;k<2;k++) {
                int id=logo?scene_native_palette(slot_palette[k][1]):-1;
                hud_renderer_slot(slot_palette[k][0],id>=0?scene_render_fade_palette(scene_palette((unsigned)id)):NULL);
                if (logo && !title_fix && id<0) debugf("MSX ENDING fix palette %03X not in the pack\n",slot_palette[k][1]);
            }
            title_fix=logo;
        }
    }
    /* B26: the frame's sprite windows and layers in their SCB slot order
     * (msx_draw_order, gameplay.c): window A holds the sprites in +1E
     * order, the player among them at its +1E (msx_game_depth), window B
     * the +15 bit 2 ones (e.g. Mission 2's exit marker 0B6F6A, +1E FFF1,
     * and the gate's frame 03A82E: over Marco when he walks through). */
    msx_draw_order_t layout=game.in_stage?msx_draw_order(game.flow.mission,game.flow.stage):msx_draw_order(0,0);
    /* The ending's screens with maps: the table of 01AA28 allots the sprite window of the +15 bit 2 entries first (the
     * title's 0A7D52: sprites 1..40, RAM 10B95C = 0), the layers above it (41..136) and the other window above them
     * (RAM 10B954 = 0x88; MAME capture T1, VRAM 73650: the picture 0A8602 in 21..40, the root's program in 380). */
    if (ending_layers) {layout.back=0;layout.front=0x1f;layout.normal_mid=false;}
    scene_render_layers(game.camera,game.camera_height,game.backdrop_after,neo_lspc_phase(&game.lspc),layout.back,true);
    if (ending_layers) {
        rdpq_set_scissor(8,8,312,232);
        for (unsigned i=0;i<game.end.draw_count;i++) if (game.end.draws[i].attributes&4u) draw_end(&game.end.draws[i],false);
    }
    /* Sprites with attribute bit 2 (+15 bit 2) lie in window B. Every
     * sprite is clipped to the arcade's 304x224 window, like the layers. */
    rdpq_set_scissor(8,8,312,232);
    /* 0113EA: the original sorts the frame's sprite-list entries by the
     * priority word +1E (two stable counting passes, low then high byte)
     * and lists them in that order, so a higher +1E draws over a lower one
     * (an item, +1E 0x8838, over the wagon's canvas, 0x8700); equal words
     * keep the actor-list order. */
    static uint8_t order[NEO_WORLD_DRAWS];
    {
        unsigned n=game.world.draw_count;
        for (unsigned i=0;i<n;i++) {
            unsigned j=i;
            while (j && game.world.draws[order[j-1]].z>game.world.draws[i].z) {order[j]=order[j-1];j--;}
            order[j]=(uint8_t)i;
        }
    }
    if (layout.normal_mid) draw_window_a(order,bank_id,frame);
    else for (unsigned k=0;k<game.world.draw_count;k++) {const neo_world_draw_t *d=&game.world.draws[order[k]];if (d->attributes&4u) draw_native(d,false);}
    scene_render_layers(game.camera,game.camera_height,game.backdrop_after,neo_lspc_phase(&game.lspc),layout.front,false);
    rdpq_set_scissor(8,8,312,232);
    if (layout.normal_mid) {for (unsigned k=0;k<game.world.draw_count;k++) {const neo_world_draw_t *d=&game.world.draws[order[k]];if (d->attributes&4u) draw_native(d,false);}}
    else draw_window_a(order,bank_id,frame);
    for (unsigned owner=0;owner<2;owner++) {
        const msx_bullet_t *list=owner?game.enemy_bullets:game.bullets;
        unsigned n=owner?MSX_ENEMY_BULLETS:MSX_BULLETS;
        for (unsigned i=0;i<n;i++) if (list[i].active) {
            int x=list[i].x-game.camera;
            if (x>=-16 && x<336) draw_projectile(&list[i],owner);
        }
    }
    scene_render_foreground_fog();
    /* Mission-end actors (MISSION COMPLETE letters 06090A), created after
     * the mission actor: above the world's sprites, below the fix layer. */
    for (unsigned i=0;i<game.end.draw_count;i++) if (!ending_layers || !(game.end.draws[i].attributes&4u)) draw_end(&game.end.draws[i],false);
    /* The mission actor's CONTINUE? and digit (program 018120). */
    for (unsigned i=0;i<game.continue_sprites.draw_count;i++) draw_end(&game.continue_sprites.draws[i],false);
    rdpq_set_scissor(0,0,320,240);
    msx_perf_mark(MSX_PERF_ACTORS);
    /* The original fix layer above every layer, on the 304x224 window. */
    /* The fix layer's palettes are outside the fade (MAME runK: slots 0..9 keep their colours). */
    scene_render_set_fade(0,0,0);
    rdpq_set_scissor(8,8,312,232);
    hud_renderer_draw(&game.hud);rdpq_set_scissor(0,0,320,240);
    scene_render_forget_texture();
    if (diagnostics) {
        scene_render_box(28,20,264,40,ink);scene_render_box(28,202,264,24,ink);
    }
    // Fonts are last: their own uploads may replace TMEM texture/palette data.
    if (diagnostics) {
        scene_render_text(32,24,"MSX V10 - MISSION 1");
        char status[40];
        if (game.vehicle.active) snprintf(status,sizeof(status),"HP:%u VEHICLE:%u",game.health,game.vehicle.health);
        else snprintf(status,sizeof(status),"HP:%u REBELS:%u/%u CP:%s",game.health,game.kills,game.world.spawned,game.checkpoint?"YES":"NO");
        scene_render_text(32,38,status);
        scene_render_text(32,204,"MOVE / A:JUMP B:FIRE");scene_render_text(32,216,"START:LAB R:RESTART");
    }
    msx_perf_mark(MSX_PERF_HUD);
    scene_render_end();msx_perf_mark(MSX_PERF_END);
    msx_perf_counts(scene_render_draw_count(),neo_world_alive(&game.world));
    msx_perf_frame_end();
}
