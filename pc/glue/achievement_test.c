#include "../../decomp/include/ps2/veronica/prog/types.h"
#include "../../decomp/include/ps2/veronica/prog/main.h"
#include "../../decomp/include/ps2/veronica/prog/adv.h"
#include "../src/host/achievement_test.h"
#include "../src/host/fileio.h"
#include <rc_api_runtime.h>
#include <rc_runtime.h>
#include "md5.h"
#include <stdlib.h>

extern ADV_WORK AdvWork;

static unsigned pending_unlocks;
static unsigned frame_unlocks;
static rc_runtime_t runtime;
static unsigned active_rules;
static int sync_ready;
const unsigned achievement_ids[ACHIEVEMENT_TEST_COUNT] = {
    324801, 324803, 324800, 324805, 324806, 324804,
    324802, 324807, 324808, 324809, 324810, 324812, 324813, 324814,
    324815, 324816, 324817, 324818, 324819, 324820, 324821, 324822, 324823, 324824
};

int achievement_test_sync_ready(void) { return __atomic_load_n(&sync_ready, __ATOMIC_ACQUIRE); }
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

unsigned achievement_test_take_unlocks(void)
{
    return __atomic_exchange_n(&pending_unlocks, 0, __ATOMIC_RELAXED);
}

/* SLUS-20184 EE addresses from the published rules. Read the equivalent native
   fields explicitly so the host struct layout and pointer values stay private. */
static int RC_CCONV mapped_address(uint32_t address)
{
    switch (address) {
    case 0x4328ec: case 0x433140: case 0x433142: case 0x433184: case 0x433185:
    case 0x433192: case 0x433197: case 0x43319e: case 0x4331a1: case 0x4331a8: case 0x4331a9:
    case 0x4331ae: case 0x4331b2: case 0x4331b3: case 0x4331ca:
    case 0x433210: case 0x433212: case 0x433222: case 0x433224: case 0x43322e:
    case 0x433292: case 0x433293: case 0x433297: case 0x433298: case 0x43329a: case 0x4332a2: case 0x4332a3:
    case 0x43396c: case 0x43396d: case 0x43396e: case 0x4339a0: case 0x44e264: case 0x4f88bb:
        return 1;
    default:
        return 0;
    }
}

static unsigned read_byte(uint32_t address)
{
    switch (address) {
    case 0x4328ec: return (unsigned char)cam.ncut;
    case 0x433140: return sys->ss_flg & 0xff;
    case 0x433142: return (sys->ss_flg >> 16) & 0xff;
    case 0x433184: return (unsigned char)sys->ply_id;
    case 0x433185: return (unsigned char)sys->stg_no;
    case 0x433186: return (unsigned char)sys->rom_no;
    case 0x433192: return (sys->ev_flg[0] >> 16) & 0xff;
    case 0x433197: return (sys->ev_flg[1] >> 24) & 0xff;
    case 0x43319e: return (sys->ev_flg[3] >> 16) & 0xff;
    case 0x4331a1: return (sys->ev_flg[4] >> 8) & 0xff;
    case 0x4331a8: return sys->ev_flg[6] & 0xff;
    case 0x4331a9: return (sys->ev_flg[6] >> 8) & 0xff;
    case 0x4331ae: return (sys->ev_flg[7] >> 16) & 0xff;
    case 0x4331b2: return (sys->ev_flg[8] >> 16) & 0xff;
    case 0x4331b3: return (sys->ev_flg[8] >> 24) & 0xff;
    case 0x4331ca: return (sys->ev_flg[14] >> 16) & 0xff;
    case 0x433210: return sys->it_flg[0] & 0xff;
    case 0x433212: return (sys->it_flg[0] >> 16) & 0xff;
    case 0x433222: return (sys->it_flg[4] >> 16) & 0xff;
    case 0x433224: return sys->it_flg[5] & 0xff;
    case 0x43322e: return (sys->it_flg[7] >> 16) & 0xff;
    case 0x433292: return (sys->ed_flg[0] >> 16) & 0xff;
    case 0x433293: return (sys->ed_flg[0] >> 24) & 0xff;
    case 0x433297: return (sys->ed_flg[1] >> 24) & 0xff;
    case 0x433298: return sys->ed_flg[2] & 0xff;
    case 0x43329a: return (sys->ed_flg[2] >> 16) & 0xff;
    case 0x4332a2: return (sys->ed_flg[4] >> 16) & 0xff;
    case 0x4332a3: return (sys->ed_flg[4] >> 24) & 0xff;
    /* GetFile stores the three file categories in Claire's file bitset. */
    case 0x43396c: case 0x43396d: case 0x43396e:
        return (sys->itm[383] >> (8 * (address - 0x43396c))) & 0xff;
    case 0x4339a0: case 0x4339a1: case 0x4339a2: case 0x4339a3:
        return ((uint32_t)sys->time >> (8 * (address - 0x4339a0))) & 0xff;
    case 0x44e264: case 0x44e265: case 0x44e266: case 0x44e267:
        return ((uint32_t)sys->evt_tim >> (8 * (address - 0x44e264))) & 0xff;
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
            frame_unlocks |= 1u << i;
            host_log("achievement test: official rule %u triggered\n", event->id);
        } else if (event->type == RC_RUNTIME_EVENT_ACHIEVEMENT_DISABLED) {
            active_rules &= ~(1u << i);
            host_log("achievement test: rule %u uses unmapped PS2 address 0x%08x\n",
                     event->id, (unsigned)event->value);
        }
        return;
    }
}

static void load_cached_set(const char* path)
{
    FILE* file = pc_fopen(path, "rb");
    if (!file) {
        host_log("achievement test: cannot open RAIntegration cache '%s'\n", path);
        return;
    }

    enum { MAX_CACHE_BYTES = 2 * 1024 * 1024 };
    char* body = malloc(MAX_CACHE_BYTES + 1);
    if (!body) {
        fclose(file);
        host_log("achievement test: unable to allocate cache buffer\n");
        return;
    }
    size_t length = fread(body, 1, MAX_CACHE_BYTES, file);
    int complete = !ferror(file) && feof(file);
    fclose(file);
    body[length] = '\0';
    if (!complete) {
        host_log("achievement test: cache is unreadable or too large\n");
        free(body);
        return;
    }

    /* RAIntegration's local cache uses the same JSON format as Fetch Game Sets. */
    rc_api_server_response_t cached = { body, length, 200 };
    rc_api_fetch_game_sets_response_t game = { 0 };
    int result = rc_api_process_fetch_game_sets_server_response(&game, &cached);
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
                        active_rules |= 1u << i;
                    }
                }
            }
        }
        rc_runtime_validate_addresses(&runtime, on_event, mapped_address);
        if (active_rules == (1u << ACHIEVEMENT_TEST_COUNT) - 1) {
            host_log("achievement test: %d official rules loaded from the local cache\n", ACHIEVEMENT_TEST_COUNT);
            const char* sync = getenv("RECVX_ACHIEVEMENT_SYNC");
            if (sync && strcmp(sync, "1") == 0) {
                int verified = verified_disc();
                __atomic_store_n(&sync_ready, verified, __ATOMIC_RELEASE);
                host_log("achievement sync: %s\n", verified ? "ready" : "requires the verified US disc");
            }
        } else {
            host_log("achievement test: expected %d supported Code: Veronica X rules in the cache\n", ACHIEVEMENT_TEST_COUNT);
            active_rules = 0;
            rc_runtime_destroy(&runtime);
        }
    } else {
        host_log("achievement test: expected the RAIntegration set cache for PS2 game 1303\n");
    }
    rc_api_destroy_fetch_game_sets_response(&game);
    free(body);
}

void achievement_test_frame(void)
{
    static int initialized;
    if (!initialized) {
        initialized = 1;
        const char* path = getenv("RECVX_ACHIEVEMENT_TEST");
        if (path && *path) load_cached_set(path);
    }
    if (active_rules && sys) {
        frame_unlocks = 0;
        rc_runtime_do_frame(&runtime, on_event, peek, NULL, NULL);
        if (frame_unlocks) __atomic_fetch_or(&pending_unlocks, frame_unlocks, __ATOMIC_RELAXED);
    }
}
