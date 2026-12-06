#include "../../decomp/include/ps2/veronica/prog/types.h"
#include "../../decomp/include/ps2/veronica/prog/main.h"
#include "../../decomp/include/ps2/veronica/prog/adv.h"
#include "../../decomp/include/ps2/veronica/prog/ranking.h"
#include "../../decomp/include/ps2/veronica/prog/sdfunc.h"
#include "../src/host/achievement_test.h"
#include "../src/ps2_platform.h"
#include <rc_api_runtime.h>
#include <rc_runtime.h>
#include <rc_runtime_types.h>
#include "md5.h"
#include <stdlib.h>

extern ADV_WORK AdvWork;
extern RANK_WORK rkw;

enum { PS2_ITEM_FLAGS = 0x433210 };

static uint64_t pending_unlocks;
static char badge_names[ACHIEVEMENT_TEST_COUNT][32];
static uint64_t frame_unlocks;
static int sound_requested;
static rc_runtime_t runtime;
static uint64_t active_rules;
static int sync_ready;
static int can_fetch;
static int difficulty_blocks_sync;
static char* server_rules;
_Static_assert(ACHIEVEMENT_TEST_COUNT > 0 && ACHIEVEMENT_TEST_COUNT <= 64, "Achievement masks hold 64 rules");
const unsigned achievement_ids[ACHIEVEMENT_TEST_COUNT] = {
    324801, 324803, 324800, 324805, 324806, 324804,
    324802, 324807, 324808, 324809, 324810, 324812, 324813, 324814,
    324815, 324816, 324817, 324818, 324819, 324820, 324821, 324822, 324823, 324824,
    324825, 324826, 324827, 324828, 324829, 324830, 324831, 324832, 324833, 324834,
    324835, 324836, 324837, 324838, 324839, 324840, 324841, 324842, 324843, 324844,
    324845, 324846, 324847, 324848, 324849, 324850, 324851, 324852, 324853, 324854,
    324855, 324856, 324857, 324858, 324859, 324860, 324861, 324862
};

int achievement_test_sync_ready(void) { return __atomic_load_n(&sync_ready, __ATOMIC_ACQUIRE); }
int achievement_test_can_fetch(void) { return __atomic_load_n(&can_fetch, __ATOMIC_ACQUIRE); }
int achievement_test_difficulty_blocks_sync(void) { return __atomic_load_n(&difficulty_blocks_sync, __ATOMIC_RELAXED); }

void achievement_test_queue_server_rules(char* json)
{
    free(__atomic_exchange_n(&server_rules, json, __ATOMIC_ACQ_REL));
}
extern int cdvd_read_sectors(uint32_t lsn, uint32_t count, void* dst);
extern int cdvd_find_file(const char* path, uint32_t* lsn, uint32_t* size);

/* Casual sync only accepts the retail USA executable verified in PCSX2. */
static int verified_disc(void)
{
    static const unsigned char expected[16] = {
        0xec, 0x3f, 0x6f, 0x87, 0xe6, 0x68, 0xde, 0xd2, 0x3e, 0xaf, 0xaa, 0xbd, 0xa8, 0x57, 0x6f, 0x48
    };
    static const unsigned char name[] = "SLUS_201.84";
    unsigned char sector[2048], digest[16];
    uint32_t lsn, size;
    md5_state_t hash;
    if (!cdvd_find_file("SLUS_201.84;1", &lsn, &size) || size != 10642948) return 0;
    md5_init(&hash);
    md5_append(&hash, name, sizeof name - 1);
    while (size) {
        if (!cdvd_read_sectors(lsn++, 1, sector)) return 0;
        unsigned count = size < sizeof sector ? size : sizeof sector;
        md5_append(&hash, sector, count);
        size -= count;
    }
    md5_finish(&hash, digest);
    return memcmp(digest, expected, sizeof digest) == 0;
}

uint64_t achievement_test_take_unlocks(void)
{
    return __atomic_exchange_n(&pending_unlocks, 0, __ATOMIC_ACQUIRE);
}

const char* achievement_test_badge_name(unsigned index) { return badge_names[index]; }

void achievement_test_request_sound(void)
{
    __atomic_store_n(&sound_requested, 1, __ATOMIC_RELAXED);
}

void achievement_test_play_sound(void)
{
    if (__atomic_exchange_n(&sound_requested, 0, __ATOMIC_RELAXED) &&
        g_config.show_achievement_notifications && g_config.achievement_notification_sound) {
        /* ItemTaskCheck plays system sound 3. -64 sends gain 64 instead of the default 127. */
        CallSystemSeEx(3, -64);
    }
}

/* SLUS-20184 EE addresses from the published rules. Read the equivalent native
   fields explicitly so the host struct layout and pointer values stay private. */
static int RC_CCONV mapped_address(uint32_t address)
{
    if (address - PS2_ITEM_FLAGS < sizeof sys->it_flg) return 1;
    switch (address) {
    case 0x4326c4: case 0x4326fc: case 0x4328ec: case 0x433140: case 0x433142:
    case 0x433180: case 0x433184: case 0x433185:
    case 0x433192: case 0x433194: case 0x433197: case 0x43319a: case 0x43319e:
    case 0x4331a1: case 0x4331a8: case 0x4331a9:
    case 0x4331ae: case 0x4331b1: case 0x4331b2: case 0x4331b3: case 0x4331b5:
    case 0x4331b8: case 0x4331bb: case 0x4331bc: case 0x4331c0: case 0x4331c2: case 0x4331c4:
    case 0x4331c7: case 0x4331ca: case 0x4331cb:
    case 0x433292: case 0x433293: case 0x433297: case 0x433298: case 0x43329a: case 0x4332a2: case 0x4332a3:
    case 0x4332a4: case 0x4332a8: case 0x4332aa: case 0x4332ac: case 0x4332b0: case 0x4332b8:
    case 0x4332bb: case 0x4332bf:
    case 0x43396c: case 0x43396d: case 0x43396e: case 0x4339a0: case 0x4339aa: case 0x44e264:
    case 0x4f8190: case 0x4f8198: case 0x4f88bb:
        return 1;
    default:
        return 0;
    }
}

static unsigned read_byte(uint32_t address)
{
    uint32_t item_offset = address - PS2_ITEM_FLAGS;
    if (item_offset < sizeof sys->it_flg)
        return (sys->it_flg[item_offset / 4] >> (8 * (item_offset % 4))) & 0xff;

    switch (address) {
    case 0x4326c4: return (unsigned char)ply.wpnr_no;
    case 0x4326fc: return (unsigned char)ply.hp;
    case 0x4328ec: return (unsigned char)cam.ncut;
    case 0x433140: return sys->ss_flg & 0xff;
    case 0x433142: return (sys->ss_flg >> 16) & 0xff;
    case 0x433180: case 0x433181: case 0x433182: case 0x433183:
        return ((uint32_t)sys->save_ct >> (8 * (address - 0x433180))) & 0xff;
    case 0x433184: return (unsigned char)sys->ply_id;
    case 0x433185: return (unsigned char)sys->stg_no;
    case 0x433186: return (unsigned char)sys->rom_no;
    case 0x433192: return (sys->ev_flg[0] >> 16) & 0xff;
    case 0x433194: return sys->ev_flg[1] & 0xff;
    case 0x433197: return (sys->ev_flg[1] >> 24) & 0xff;
    case 0x43319a: return (sys->ev_flg[2] >> 16) & 0xff;
    case 0x43319e: return (sys->ev_flg[3] >> 16) & 0xff;
    case 0x4331a1: return (sys->ev_flg[4] >> 8) & 0xff;
    case 0x4331a8: return sys->ev_flg[6] & 0xff;
    case 0x4331a9: return (sys->ev_flg[6] >> 8) & 0xff;
    case 0x4331ae: return (sys->ev_flg[7] >> 16) & 0xff;
    case 0x4331b1: return (sys->ev_flg[8] >> 8) & 0xff;
    case 0x4331b2: return (sys->ev_flg[8] >> 16) & 0xff;
    case 0x4331b3: return (sys->ev_flg[8] >> 24) & 0xff;
    case 0x4331b5: return (sys->ev_flg[9] >> 8) & 0xff;
    case 0x4331b8: return sys->ev_flg[10] & 0xff;
    case 0x4331bb: return (sys->ev_flg[10] >> 24) & 0xff;
    case 0x4331bc: return sys->ev_flg[11] & 0xff;
    case 0x4331c0: return sys->ev_flg[12] & 0xff;
    case 0x4331c2: return (sys->ev_flg[12] >> 16) & 0xff;
    case 0x4331c4: return sys->ev_flg[13] & 0xff;
    case 0x4331c7: return (sys->ev_flg[13] >> 24) & 0xff;
    case 0x4331ca: return (sys->ev_flg[14] >> 16) & 0xff;
    case 0x4331cb: return (sys->ev_flg[14] >> 24) & 0xff;
    case 0x433292: return (sys->ed_flg[0] >> 16) & 0xff;
    case 0x433293: return (sys->ed_flg[0] >> 24) & 0xff;
    case 0x433297: return (sys->ed_flg[1] >> 24) & 0xff;
    case 0x433298: return sys->ed_flg[2] & 0xff;
    case 0x43329a: return (sys->ed_flg[2] >> 16) & 0xff;
    case 0x4332a2: return (sys->ed_flg[4] >> 16) & 0xff;
    case 0x4332a3: return (sys->ed_flg[4] >> 24) & 0xff;
    case 0x4332a4: return sys->ed_flg[5] & 0xff;
    case 0x4332a8: return sys->ed_flg[6] & 0xff;
    case 0x4332aa: return (sys->ed_flg[6] >> 16) & 0xff;
    case 0x4332ac: return sys->ed_flg[7] & 0xff;
    case 0x4332b0: return sys->ed_flg[8] & 0xff;
    case 0x4332b8: return sys->ed_flg[10] & 0xff;
    case 0x4332bb: return (sys->ed_flg[10] >> 24) & 0xff;
    case 0x4332bf: return (sys->ed_flg[11] >> 24) & 0xff;
    /* GetFile stores the three file categories in Claire's file bitset. */
    case 0x43396c: case 0x43396d: case 0x43396e:
        return (sys->itm[383] >> (8 * (address - 0x43396c))) & 0xff;
    case 0x4339a0: case 0x4339a1: case 0x4339a2: case 0x4339a3:
        return ((uint32_t)sys->time >> (8 * (address - 0x4339a0))) & 0xff;
    /* The published Retry rule reads both adjacent 16-bit counters. */
    case 0x4339aa: return (unsigned char)sys->retry_ct;
    case 0x4339ab: return (uint16_t)sys->retry_ct >> 8;
    case 0x4339ac: return (unsigned char)sys->clear_ct;
    case 0x4339ad: return (uint16_t)sys->clear_ct >> 8;
    case 0x44e264: case 0x44e265: case 0x44e266: case 0x44e267:
        return ((uint32_t)sys->evt_tim >> (8 * (address - 0x44e264))) & 0xff;
    case 0x4f8190: return (unsigned char)rkw.ranking;
    case 0x4f8198: return (unsigned char)rkw.mode_01;
    case 0x4f88bb: return (unsigned char)AdvWork.FromTitle;
    default: return 0;
    }
}

static uint32_t RC_CCONV peek(uint32_t address, uint32_t bytes, void* userdata)
{
    uint32_t value = 0;
    (void)userdata;
    for (uint32_t i = 0; i < bytes; ++i) value |= read_byte(address + i) << (8 * i);
    return value;
}

static void RC_CCONV on_event(const rc_runtime_event_t* event)
{
    for (unsigned i = 0; i < ACHIEVEMENT_TEST_COUNT; ++i) {
        if (event->id != achievement_ids[i]) continue;
        if (event->type == RC_RUNTIME_EVENT_ACHIEVEMENT_TRIGGERED) {
            frame_unlocks |= UINT64_C(1) << i;
            host_log("achievement test: official rule %u triggered\n", event->id);
        } else if (event->type == RC_RUNTIME_EVENT_ACHIEVEMENT_DISABLED) {
            active_rules &= ~(UINT64_C(1) << i);
            host_log("achievement test: rule %u uses unmapped PS2 address 0x%08x\n",
                     event->id, (unsigned)event->value);
        }
        return;
    }
}

static void load_set(const char* body, size_t length, int from_server)
{
    /* RAIntegration's local cache uses the same JSON format as Fetch Game Sets. */
    rc_api_server_response_t response = { body, length, 200 };
    rc_api_fetch_game_sets_response_t game = { 0 };
    int result = rc_api_process_fetch_game_sets_server_response(&game, &response);
    if (result == RC_OK && game.response.succeeded && game.id == 1303) {
        rc_runtime_init(&runtime);
        for (unsigned s = 0; s < game.num_sets; ++s) {
            const rc_api_achievement_set_definition_t* set = &game.sets[s];
            if (set->type != RC_ACHIEVEMENT_SET_TYPE_CORE) continue;
            for (unsigned a = 0; a < set->num_achievements; ++a) {
                const rc_api_achievement_definition_t* achievement = &set->achievements[a];
                for (unsigned i = 0; i < ACHIEVEMENT_TEST_COUNT; ++i) {
                    if (achievement->id == achievement_ids[i] && achievement->definition &&
                        rc_runtime_activate_achievement(&runtime, achievement_ids[i], achievement->definition, NULL, 0) == RC_OK) {
                        active_rules |= UINT64_C(1) << i;
                        if (achievement->badge_name && strlen(achievement->badge_name) < sizeof badge_names[i])
                            strcpy(badge_names[i], achievement->badge_name);
                    }
                }
            }
        }
        rc_runtime_validate_addresses(&runtime, on_event, mapped_address);
        if (active_rules == (UINT64_MAX >> (64 - ACHIEVEMENT_TEST_COUNT))) {
            host_log("achievements: %d rules loaded from %s\n", ACHIEVEMENT_TEST_COUNT,
                     from_server ? "RetroAchievements" : "the local RAIntegration cache");
            if (from_server) {
                __atomic_store_n(&sync_ready, 1, __ATOMIC_RELEASE);
                host_log("achievement sync: ready\n");
            }
        } else {
            host_log("achievements: expected %d supported Code: Veronica X rules\n", ACHIEVEMENT_TEST_COUNT);
            active_rules = 0;
            rc_runtime_destroy(&runtime);
        }
    } else {
        host_log("achievements: could not load the set for PS2 game 1303\n");
    }
    rc_api_destroy_fetch_game_sets_response(&game);
}

static void load_cached_set(const char* path)
{
    FILE* file = pc_fopen(path, "rb");
    if (!file) {
        host_log("achievements: cannot open RAIntegration cache '%s'\n", path);
        return;
    }
    enum { MAX_CACHE_BYTES = 2 * 1024 * 1024 };
    char* body = malloc(MAX_CACHE_BYTES + 1);
    if (body) {
        size_t length = fread(body, 1, MAX_CACHE_BYTES, file);
        body[length] = '\0';
        if (!ferror(file) && feof(file)) load_set(body, length, 0);
        else host_log("achievements: cache is unreadable or too large\n");
    }
    fclose(file);
    free(body);
}

void achievement_test_initialize(void)
{
    if (g_config.achievement_sync) {
        int verified = verified_disc();
        __atomic_store_n(&can_fetch, verified, __ATOMIC_RELEASE);
        host_log("achievement sync: %s\n",
                 verified ? "sign in to fetch the set from RetroAchievements" : "requires the verified US disc");
        return;
    }
    const char* cache = g_config.achievement_cache;
    if (cache[0] == '/' || cache[0] == '\\' || (cache[0] && cache[1] == ':')) {
        load_cached_set(cache);
    } else if (cache[0]) {
        char path[sizeof g_config.save_dir + sizeof g_config.achievement_cache];
        snprintf(path, sizeof path, "%s/%s", g_config.save_dir, cache);
        load_cached_set(path);
    }
}

void achievement_test_frame(void)
{
    static int skipped_mode;
    if (g_config.achievement_sync && sys) {
        int blocked = (sys->tk_flg & 0x80) && (sys->gm_mode == 1 || sys->gm_mode == 2);
        if (blocked != achievement_test_difficulty_blocks_sync()) {
            __atomic_store_n(&difficulty_blocks_sync, blocked, __ATOMIC_RELAXED);
            if (blocked) host_log("achievement sync: Main Game requires Normal difficulty\n");
        }
    }
    if (achievement_test_can_fetch()) {
        char* body = __atomic_exchange_n(&server_rules, NULL, __ATOMIC_ACQ_REL);
        if (body) {
            if (!active_rules) load_set(body, strlen(body), 1);
            free(body);
        }
    }
    if (active_rules && sys) {
        /* The mapped online rules cover the Normal US campaign. Skip other modes
           before evaluating any triggers so their progress cannot carry over. */
        if (g_config.achievement_sync && sys->gm_mode != 0) {
            skipped_mode = 1;
            return;
        }
        if (skipped_mode) {
            for (unsigned i = 0; i < ACHIEVEMENT_TEST_COUNT; ++i) {
                rc_trigger_t* trigger = rc_runtime_get_achievement(&runtime, achievement_ids[i]);
                if (trigger && trigger->state != RC_TRIGGER_STATE_TRIGGERED) rc_reset_trigger(trigger);
            }
            skipped_mode = 0;
        }
        frame_unlocks = 0;
        rc_runtime_do_frame(&runtime, on_event, peek, NULL, NULL);
        if (frame_unlocks) __atomic_fetch_or(&pending_unlocks, frame_unlocks, __ATOMIC_RELEASE);
    }
}
