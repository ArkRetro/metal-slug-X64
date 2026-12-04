/* The N64 pad's vehicle exits (docs/CONTROLES.md, src/gameplay.c
 * msx_game_mount_pad): player 1's input words 0CA1B8 while riding.
 *  - A+B held (fire + jump) keeps bits 4 and 5 but no bit 7 (0CA1B0's A+B,
 *    the exit with attack, comes only from C-up);
 *  - C-up holds A and B: bit 7, new on its first update (SV-001 093A08,
 *    Camel 034BA0, Slugnoid 0971F8, Mission 3 vehicle 0AD01A);
 *  - C-down holds down and presses B only when the vehicle's exit_ready
 *    (SV-001 09315E crouched: B -> 0937C6), released between presses;
 *  - on foot C-up / C-down add nothing and A+B is the original's bit 7.
 * The vehicles' predicates themselves are checked on the MAME families
 * (tools/test_neo_family.c, tankjump / slugp0..3 / m3veh2). */
#include <stdio.h>
#include <string.h>
#include "../src/gameplay.h"
#include "../src/neo_region.h"
static msx_game_t g;
static int fails;
static void expect(const char *what,uint8_t fresh,uint8_t held,uint8_t want_fresh,uint8_t want_held) {
    bool ok=fresh==want_fresh && held==want_held;
    printf("%s %s: fresh %02x held %02x\n",ok?"ok  ":"FAIL",what,fresh,held);
    if (!ok) fails++;
}
static void pad(int stick,bool jump,bool fire) {msx_game_mount_pad(&g,stick,jump,fire);}
int main(void) {
    memset(&g,0,sizeof(g));
    /* On foot: A+B is bit 7 (0CA1B0), C-up / C-down nothing. */
    g.mount=MSX_MOUNT_NONE;g.vehicle_attack_exit=true;g.vehicle_exit=true;
    pad(0,false,false);expect("on foot, C-up and C-down",g.world.pad[0],g.world.pad[1],0,0);
    g.vehicle_attack_exit=g.vehicle_exit=false;
    pad(0,true,true);expect("on foot, A+B",g.world.pad[0],g.world.pad[1],0xb0,0xb0);
    pad(0,false,false);
    /* Riding the SV-001 (slot kind 1, node 0x8000|5) standing: 092CC2. */
    neo_gactor_t *a=&g.world.gactors[5];a->active=true;a->index=5;ga_sl(a,0,0x92cc2);ga_sb(a,0x15,0x40);
    uint8_t *b=g.world.vslots.slot[0].b;b[0]=0x80;b[1]=5;b[0x21]=1;
    g.mount=MSX_MOUNT_RIDE;
    pad(0,true,true);expect("riding, A+B",g.world.pad[0],g.world.pad[1],0x30,0x30);
    pad(0,true,true);expect("riding, A+B held",g.world.pad[0],g.world.pad[1],0x00,0x30);
    pad(0,false,false);
    g.vehicle_attack_exit=true;
    pad(0,false,false);expect("riding, C-up",g.world.pad[0],g.world.pad[1],0xb0,0xb0);
    pad(0,false,false);expect("riding, C-up held",g.world.pad[0],g.world.pad[1],0x00,0xb0);
    g.vehicle_attack_exit=false;pad(0,false,false);
    /* C-down: standing (not ready) down only; crouched (09315E) B pressed, then released, then pressed. */
    g.vehicle_exit=true;
    pad(0,false,false);expect("riding, C-down standing",g.world.pad[0],g.world.pad[1],0x02,0x02);
    ga_sl(a,0,0x9315e);
    pad(0,false,false);expect("riding, C-down crouched",g.world.pad[0],g.world.pad[1],0x22,0x22);
    pad(0,false,false);expect("riding, C-down crouched (B released)",g.world.pad[0],g.world.pad[1],0x02,0x02);
    pad(0,false,false);expect("riding, C-down crouched (B again)",g.world.pad[0],g.world.pad[1],0x22,0x22);
    /* In the air (+15 bit 6 clear) the jump out is not taken: down only. */
    ga_sb(a,0x15,0);pad(0,false,false);pad(0,false,false);expect("riding, C-down in the air",g.world.pad[0],g.world.pad[1],0x02,0x02);
    /* The copy 093C9A of Mission 3 (+0x11E0). */
    ga_sl(a,0,0x9315eu + 0x11e0u);ga_sb(a,0x15,0x40);pad(0,false,false);expect("riding the M3 copy, C-down crouched",g.world.pad[0],g.world.pad[1],0x22,0x22);
    g.vehicle_exit=false;
    if (fails) {printf("FAIL: vehicle pad %d\n",fails);return 1;}
    printf("PASS: vehicle pad: A+B riding has no bit 7, C-up is 0CA1B0's A+B, C-down presses B on exit_ready, nothing on foot\n");
    return 0;
}
