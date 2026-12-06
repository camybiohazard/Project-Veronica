#include "achievement_account.h"
#include "achievement_credentials.h"
#include <SDL3/SDL.h>
#include <rc_api_user.h>
#include <rc_api_runtime.h>
extern void host_log(const char* fmt, ...);
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#endif

enum { SYNC_IDLE, SYNC_PENDING, SYNC_CONFIRMED, SYNC_ALREADY_EARNED, SYNC_FAILED, SYNC_SIGN_IN_FIRST };
enum { VERONICA_ID = 1303 };
static SDL_AtomicInt state, sync_results[ACHIEVEMENT_TEST_COUNT];
static uint64_t account_unlocks;
static SDL_AtomicInt history_available, open_requested;
static SDL_AtomicInt saved_sign_in, credential_notice;
static char username[64], token[256];
static const char veronica_us_hash[] = "ec3f6f87e668ded23eafaabda8576f48";

const enum AchievementTest achievement_account_list[ACHIEVEMENT_ACCOUNT_LIST_COUNT] = {
    ACHIEVEMENT_TEST_MONSTER, ACHIEVEMENT_TEST_STEVE, ACHIEVEMENT_TEST_M100P, ACHIEVEMENT_TEST_DOG_MONSTER,
    ACHIEVEMENT_TEST_USER_GUIDE, ACHIEVEMENT_TEST_ROASTED_STEVE, ACHIEVEMENT_TEST_THANK_YOU_LADY,
    ACHIEVEMENT_TEST_SIDE_PACK, ACHIEVEMENT_TEST_BIOHAZARD_CARD, ACHIEVEMENT_TEST_GULP_WORM,
    ACHIEVEMENT_TEST_BOW_GUN, ACHIEVEMENT_TEST_CALM_DOWN_LADY, ACHIEVEMENT_TEST_LITTLE_BOY,
    ACHIEVEMENT_TEST_DEPEND_ON_ME, ACHIEVEMENT_TEST_GRENADE_LAUNCHER, ACHIEVEMENT_TEST_BIOHAZARD_EXTERMINATOR,
    ACHIEVEMENT_TEST_NOT_THIS_TIME, ACHIEVEMENT_TEST_SILVER_KEY, ACHIEVEMENT_TEST_GOOD_DOCTOR,
    ACHIEVEMENT_TEST_GHOST, ACHIEVEMENT_TEST_BRIDGE, ACHIEVEMENT_TEST_TYRANT_PASSAGE,
    ACHIEVEMENT_TEST_FINALLY_OVER, ACHIEVEMENT_TEST_NO_TIME_TO_EXPLAIN,
    ACHIEVEMENT_TEST_GO_TO_THE_SKY, ACHIEVEMENT_TEST_ASSAULT_RIFLE, ACHIEVEMENT_TEST_GAS_MASK,
    ACHIEVEMENT_TEST_OCTA_VALVE, ACHIEVEMENT_TEST_SNIPER_RIFLE, ACHIEVEMENT_TEST_CALM_DOWN_MONSTER,
    ACHIEVEMENT_TEST_SNIPER_PROFESSIONAL, ACHIEVEMENT_TEST_KNIFE_PROFESSIONAL,
    ACHIEVEMENT_TEST_CHRIS_GULP_WORM, ACHIEVEMENT_TEST_SUB_MACHINE_GUN,
    ACHIEVEMENT_TEST_CHRIS_THE_HUNTER, ACHIEVEMENT_TEST_CHRIS_SIDE_PACK, ACHIEVEMENT_TEST_ARE_YOU_ALIVE,
    ACHIEVEMENT_TEST_MODIFYING_OILS, ACHIEVEMENT_TEST_ALBINOID, ACHIEVEMENT_TEST_SURVIVALIST,
    ACHIEVEMENT_TEST_FINALLY_HERE, ACHIEVEMENT_TEST_PAPER_WEIGHT, ACHIEVEMENT_TEST_CHRIS_OCTA_VALVE,
    ACHIEVEMENT_TEST_ALFREDS_RING,
    ACHIEVEMENT_TEST_CARTOGRAPHER, ACHIEVEMENT_TEST_MAGNUM, ACHIEVEMENT_TEST_DONT_SCARE_ME,
    ACHIEVEMENT_TEST_GIANT_SPIDER, ACHIEVEMENT_TEST_BROTHERS, ACHIEVEMENT_TEST_DESAFIANDO_A_MORTE,
    ACHIEVEMENT_TEST_I_LOVE_YOU_CLAIRE, ACHIEVEMENT_TEST_STEVE_NOOOO, ACHIEVEMENT_TEST_ALEXIA,
    ACHIEVEMENT_TEST_ANTARCTIC_QUEEN,
    ACHIEVEMENT_TEST_SECRET_PLACE, ACHIEVEMENT_TEST_IS_THAT_YOU_CLAIRE, ACHIEVEMENT_TEST_MONSTER_QUEEN,
    ACHIEVEMENT_TEST_RANK_A, ACHIEVEMENT_TEST_UNDER_THREE_HOURS, ACHIEVEMENT_TEST_RETRY,
    ACHIEVEMENT_TEST_NO_SAVE, ACHIEVEMENT_TEST_KNIFE_ONLY
};

const char* const achievement_titles[ACHIEVEMENT_TEST_COUNT] = {
    "Wait, Don't Shoot", "M-100P", "It's a Monster", "Roasted Steve", "Thank You Lady", "Dog Monster",
    "User Guide", "Side Pack", "Biohazard Card", "Gulp Worm", "Bow Gun", "Calm Down Lady, I'm Here",
    "Little Boy", "See? You Can Depend On Me", "Grenade Launcher", "Biohazard Exterminator",
    "Not This Time Monster", "Silver Key", "The Good Doctor", "I'm Ghost", "Bridge",
    "Tyrant Passage", "It's Finally Over", "No Time To Explain",
    "Go to the Sky", "Go Into CS:GO", "Gas Mask", "Octa Valve Handle", "Sniper Rifle",
    "Calm Down Monster", "Sniper Professional", "Knife Professional", "Gulp Worm", "Sub Machine Gun",
    "Chris, The Hunter", "Side Pack", "Are you alive?", "Modifying Oils", "Albinoid", "Survivalist",
    "Finally Here", "Paper Weight", "Octa Valve Handle", "Alfred's Ring",
    "Cartographer", "Magnum", "Don't Scare Me You Bastard", "Giant Spider", "Brothers",
    "Desafiando a Morte", "I Love You, Claire!", "Steve Noooo", "Alexia", "Antarctic Queen",
    "Secret Place", "Is That You, Claire?", "Monster Queen", "Rank A",
    "I Need to Get Off This Island as Soon as Possible", "Retry", "No Save",
    "The Knife is the Only Thing I Need"
};

const char* const achievement_descriptions[ACHIEVEMENT_TEST_COUNT] = {
    "Meet with Steve", "Obtain the M-100P", "Clear the graveyard before meeting Steve",
    "Help Steve in under 30 seconds", "Help Steve in the Collection Display Room",
    "Claire: Kill both Cerberus at the yard", "Obtain every file in the game",
    "Get the Side Pack in the Submarine", "Get the Biohazard Card in Cargo Bay",
    "Defeat the Gulp Worm in the Exercise Yard", "Obtain the Bow Gun in the Observation Room",
    "Meet Steve in the Warehouse", "Get encouraged by Claire in the Basement Storehouse",
    "Meet Claire as Steve", "Obtain the Grenade Launcher in the Basement Storehouse",
    "Kill every enemy before escaping the Biohazard Containment Room",
    "Kill the Bandersnatch in Alfred's Office", "Obtain the Silver Key in Alexia's Bedroom",
    "Kill the Doctor in the Prison Clinic", "Meet Wesker in the Palace Courtyard",
    "Raise the bridge in the Airport Boarding Area", "Defeat Tyrant in the Passage",
    "Return to the airplane", "Reach the airplane entry panel before the clock reaches 2:20",
    "Defeat Tyrant in the transport plane cargo hold", "Obtain the Assault Rifle",
    "Obtain the Gas Mask in the B.O.W. Room", "Repair the Valve Handle into the Octa Valve Handle",
    "Obtain the Sniper Rifle", "Defeat Nosferatu without taking damage",
    "Finish Nosferatu with the Sniper Rifle and see the special cutscene",
    "Finish Nosferatu with the Knife and see the special cutscene",
    "Defeat the Gulp Worm and save Rodrigo as Chris", "Obtain the Sub Machine Gun as Chris",
    "Kill both Hunters in the Turn Table Room", "Obtain the Side Pack as Chris",
    "Meet Wesker in the Specimen Lab", "Complete the Airport oil pressure puzzle",
    "Defeat the Albinoid in the Water Pool", "Get the emblem and leave the pool without killing the Albinoid",
    "Reach Antarctica as Chris", "Obtain the Paper Weight", "Obtain the Octa Valve Handle as Chris",
    "Obtain Alfred's Ring",
    "Obtain all five maps", "Obtain the Magnum as Chris", "Kill the Poison Hunter in the Water Tank Room",
    "Kill the Giant Spider in the Sorting Room", "Save Claire as Chris",
    "Obtain the Security Card in the Detention Center as Claire",
    "Escape Steve's mutated form", "Escape Steve's mutated form without taking damage",
    "Defeat Alexia as Chris", "Defeat Alexia as Chris without taking damage",
    "Place all three jewels and open the Main Hall door", "Meet Claire in the Detention Center as Chris",
    "Defeat Alexia in the Upper Ant Farm", "Finish the game with Rank A",
    "Beat the game in under three hours", "Beat the game without using Retry", "Beat the game without saving",
    "Beat the game with the knife. Saves, your 15 starting rounds, and shotgun shells are allowed. Avoid other weapons and ammo pickups."
};

const char* achievement_account_list_title(enum AchievementTest achievement)
{
    if (achievement == ACHIEVEMENT_TEST_GULP_WORM) return "Gulp Worm (Claire)";
    if (achievement == ACHIEVEMENT_TEST_CHRIS_GULP_WORM) return "Gulp Worm (Chris)";
    if (achievement == ACHIEVEMENT_TEST_SIDE_PACK) return "Side Pack (Claire)";
    if (achievement == ACHIEVEMENT_TEST_CHRIS_SIDE_PACK) return "Side Pack (Chris)";
    if (achievement == ACHIEVEMENT_TEST_OCTA_VALVE) return "Octa Valve Handle (Claire)";
    if (achievement == ACHIEVEMENT_TEST_CHRIS_OCTA_VALVE) return "Octa Valve Handle (Chris)";
    return achievement_titles[achievement];
}

void achievement_account_open(void) { SDL_SetAtomicInt(&open_requested, 1); }
int achievement_account_take_open(void) { return SDL_SetAtomicInt(&open_requested, 0); }

int achievement_account_state(void) { return SDL_GetAtomicInt(&state); }
const char* achievement_account_username(void) { return username; }
const char* achievement_account_remember_unavailable_reason(void) { return achievement_credentials_unavailable_reason(); }
int achievement_account_has_saved_sign_in(void) { return SDL_GetAtomicInt(&saved_sign_in); }

enum { CREDENTIAL_NOTICE_NONE, CREDENTIAL_SAVE_FAILED, CREDENTIAL_REMOVE_FAILED, CREDENTIAL_EXPIRED };

const char* achievement_account_credential_notice(void)
{
    switch (SDL_GetAtomicInt(&credential_notice)) {
    case CREDENTIAL_SAVE_FAILED:
#ifdef __linux__
        return "Signed in for this session. Check that your desktop keyring is running and unlocked to save your sign-in.";
#else
        return "Signed in for this session. The system credential store could not save the sign-in.";
#endif
    case CREDENTIAL_REMOVE_FAILED: return "Could not remove the saved sign-in from the system credential store.";
    case CREDENTIAL_EXPIRED: return "Saved sign-in expired. Sign in again with your password.";
    default: return NULL;
    }
}

void achievement_account_clear(void* data, unsigned size)
{
    volatile unsigned char* bytes = data;
    while (size--) *bytes++ = 0;
}

int achievement_account_unlock_state(enum AchievementTest achievement)
{
    if (achievement_account_state() != ACH_ACCOUNT_SIGNED_IN) return -1;
    if (__atomic_load_n(&account_unlocks, __ATOMIC_RELAXED) & (UINT64_C(1) << achievement)) return 1;
    return SDL_GetAtomicInt(&history_available) ? 0 : -1;
}

uint64_t achievement_account_new_unlocks(uint64_t unlocks)
{
    if (achievement_account_state() == ACH_ACCOUNT_SIGNED_IN)
        unlocks &= ~__atomic_load_n(&account_unlocks, __ATOMIC_RELAXED);
    return unlocks;
}

int achievement_account_can_logout(void)
{
    for (unsigned i = 0; i < ACHIEVEMENT_TEST_COUNT; ++i) {
        if (SDL_GetAtomicInt(&sync_results[i]) == SYNC_PENDING) return 0;
    }
    return 1;
}

static void forget_saved_sign_in(void)
{
    if (achievement_credentials_remove())
        SDL_SetAtomicInt(&saved_sign_in, 0);
    else
        SDL_SetAtomicInt(&credential_notice, CREDENTIAL_REMOVE_FAILED);
}

static int SDLCALL forget_worker(void* unused)
{
    (void)unused;
    forget_saved_sign_in();
    SDL_SetAtomicInt(&state, ACH_ACCOUNT_SIGNED_OUT);
    return 0;
}

void achievement_account_forget(void)
{
    int current = achievement_account_state();
    if (current == ACH_ACCOUNT_SIGNING_IN || current == ACH_ACCOUNT_SIGNING_OUT ||
        current == ACH_ACCOUNT_SIGNED_IN || !achievement_account_has_saved_sign_in()) return;
    SDL_SetAtomicInt(&credential_notice, CREDENTIAL_NOTICE_NONE);
    SDL_SetAtomicInt(&state, ACH_ACCOUNT_SIGNING_OUT);
    SDL_Thread* worker = SDL_CreateThread(forget_worker, "achievement-forget", NULL);
    if (worker) SDL_DetachThread(worker);
    else {
        SDL_SetAtomicInt(&credential_notice, CREDENTIAL_REMOVE_FAILED);
        SDL_SetAtomicInt(&state, ACH_ACCOUNT_SIGNED_OUT);
    }
}

void achievement_account_logout(void)
{
    if (achievement_account_state() != ACH_ACCOUNT_SIGNED_IN || !achievement_account_can_logout()) return;
    achievement_account_clear(token, sizeof token);
    username[0] = 0;
    SDL_SetAtomicInt(&history_available, 0);
    __atomic_store_n(&account_unlocks, 0, __ATOMIC_RELAXED);
    for (unsigned i = 0; i < ACHIEVEMENT_TEST_COUNT; ++i) SDL_SetAtomicInt(&sync_results[i], SYNC_IDLE);
    SDL_SetAtomicInt(&state, ACH_ACCOUNT_SIGNED_OUT);
    SDL_SetAtomicInt(&credential_notice, CREDENTIAL_NOTICE_NONE);
    achievement_account_forget();
}

#define LOGIN_HOST "retroachievements.org"
#define LOGIN_PATH "/dorequest.php"
#define LOGIN_AGENT "ProjectVeronica/" RECVX_VERSION " rcheevos/12.5.0"
#define REPLY_CAPACITY 16384

#ifdef _WIN32
static size_t post_connect(const char* payload, char* reply, size_t capacity)
{
    HINTERNET session = WinHttpOpen(L"" LOGIN_AGENT, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET connection = NULL, request = NULL;
    DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    DWORD size = (DWORD)strlen(payload), received;
    size_t length = 0;
    if (!session || !WinHttpSetTimeouts(session, 5000, 5000, 5000, 8000)) goto done;
    connection = WinHttpConnect(session, L"" LOGIN_HOST, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!connection) goto done;
    request = WinHttpOpenRequest(connection, L"POST", L"" LOGIN_PATH, NULL, WINHTTP_NO_REFERER,
                                 WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!request || !WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof redirects) ||
        !WinHttpSendRequest(request, L"Content-Type: application/x-www-form-urlencoded\r\n", (DWORD)-1,
                            (void*)payload, size, size, 0) || !WinHttpReceiveResponse(request, NULL)) goto done;
    while (length < capacity) {
        if (!WinHttpReadData(request, reply + length, (DWORD)(capacity - length), &received)) {
            length = 0;
            break;
        }
        if (!received) break;
        length += received;
    }
done:
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    if (session) WinHttpCloseHandle(session);
    return length < capacity ? length : 0;
}
#else
static size_t post_connect(const char* payload, char* reply, size_t capacity)
{
    char limit[24];
    SDL_snprintf(limit, sizeof limit, "%u", (unsigned)capacity);
    const char* args[] = {
        "curl", "-q", "--silent", "--max-time", "12", "--max-filesize", limit,
        "--proto", "=https", "--user-agent", LOGIN_AGENT,
        "--data-binary", "@-", "https://" LOGIN_HOST LOGIN_PATH, NULL
    };
    SDL_Process* process = SDL_CreateProcess(args, true);
    if (!process) return 0;
    SDL_IOStream* input = SDL_GetProcessInput(process);
    size_t sent = input ? SDL_WriteIO(input, payload, strlen(payload)) : 0;
    if (input) SDL_CloseIO(input);
    size_t length = 0;
    int exit_code = -1;
    void* body = SDL_ReadProcess(process, &length, &exit_code);
    if (body && length && length < capacity && sent == strlen(payload) && exit_code == 0) {
        memcpy(reply, body, length);
    } else {
        if (body) achievement_account_clear(body, (unsigned)length);
        length = 0;
    }
    if (length) achievement_account_clear(body, (unsigned)length);
    SDL_free(body);
    SDL_DestroyProcess(process);
    return length;
}
#endif

static size_t send_request(rc_api_request_t* request, int initialized, char* reply, size_t capacity)
{
    size_t length = initialized == RC_OK && request->post_data ? post_connect(request->post_data, reply, capacity) : 0;
    if (request->post_data) achievement_account_clear((void*)request->post_data, (unsigned)strlen(request->post_data));
    rc_api_destroy_request(request);
    return length;
}

/* Account history is read-only. The two lists also cover accounts that
   earned some achievements in Hardcore before using the native port. */
static int fetch_unlocks(unsigned hardcore, uint64_t* mask)
{
    rc_api_request_t request = { 0 };
    rc_api_fetch_user_unlocks_request_t query = {
        .username = username, .api_token = token, .game_id = VERONICA_ID, .hardcore = hardcore
    };
    char reply[REPLY_CAPACITY];
    size_t length = send_request(&request, rc_api_init_fetch_user_unlocks_request(&request, &query), reply, sizeof reply);
    if (!length) return 0;
    rc_api_server_response_t server = { reply, length, 200 };
    rc_api_fetch_user_unlocks_response_t history;
    int ok = rc_api_process_fetch_user_unlocks_server_response(&history, &server) == RC_OK && history.response.succeeded;
    if (ok) {
        for (unsigned i = 0; i < history.num_achievement_ids; ++i) {
            for (unsigned j = 0; j < ACHIEVEMENT_TEST_COUNT; ++j) {
                if (history.achievement_ids[i] == achievement_ids[j]) *mask |= UINT64_C(1) << j;
            }
        }
    }
    rc_api_destroy_fetch_user_unlocks_response(&history);
    return ok;
}

static char* fetch_game_rules(void)
{
    enum { SET_CAPACITY = 2 * 1024 * 1024 };
    char* reply = malloc(SET_CAPACITY);
    if (!reply) return NULL;
    rc_api_request_t request = { 0 };
    rc_api_fetch_game_sets_request_t query = {
        .username = username, .api_token = token, .game_hash = veronica_us_hash
    };
    size_t length = send_request(&request, rc_api_init_fetch_game_sets_request(&request, &query), reply, SET_CAPACITY);
    if (length) {
        reply[length] = '\0';
        return reply;
    }
    free(reply);
    host_log("achievement sync: could not fetch the set from RetroAchievements\n");
    return NULL;
}

/* The password is used for the initial login only. Clear the request and reply
   after copying the renewable session token. */
static int authenticate(rc_api_request_t* request, int restoring)
{
    char reply[REPLY_CAPACITY];
    size_t length = send_request(request, RC_OK, reply, sizeof reply);

    int result = ACH_ACCOUNT_UNAVAILABLE;
    if (length) {
        rc_api_server_response_t response = { reply, length, 200 };
        rc_api_login_response_t login;
        int parsed = rc_api_process_login_server_response(&login, &response);
        if (parsed == RC_OK && login.response.succeeded && login.username && login.api_token &&
            *login.username && *login.api_token && strlen(login.username) < sizeof username &&
            strlen(login.api_token) < sizeof token) {
            SDL_strlcpy(username, login.username, sizeof username);
            SDL_strlcpy(token, login.api_token, sizeof token);
            result = ACH_ACCOUNT_SIGNED_IN;
            host_log("achievement account: sign-in verified by RetroAchievements\n");
        } else if (login.response.error_message) {
            result = ACH_ACCOUNT_REJECTED;
        }
        if (login.api_token) achievement_account_clear((void*)login.api_token, (unsigned)strlen(login.api_token));
        rc_api_destroy_login_response(&login);
        if (restoring && (parsed == RC_INVALID_CREDENTIALS || parsed == RC_EXPIRED_TOKEN)) {
            result = ACH_ACCOUNT_REJECTED;
            SDL_SetAtomicInt(&credential_notice, CREDENTIAL_EXPIRED);
            forget_saved_sign_in();
        }
    }
    achievement_account_clear(reply, sizeof reply);
    return result;
}

static void finish_login(int result)
{
    char* rules = NULL;
    if (result == ACH_ACCOUNT_SIGNED_IN) {
        uint64_t mask = 0;
        int casual = fetch_unlocks(0, &mask);
        int hardcore = fetch_unlocks(1, &mask);
        SDL_SetAtomicInt(&history_available, casual && hardcore);
        __atomic_store_n(&account_unlocks, mask, __ATOMIC_RELAXED);
        host_log("achievement account: unlock history %s\n", casual && hardcore ? "loaded" : "incomplete");
        if (achievement_test_can_fetch() && !achievement_test_sync_ready()) rules = fetch_game_rules();
    }
    SDL_SetAtomicInt(&state, result);
    if (rules) achievement_test_queue_server_rules(rules);
}

typedef struct {
    rc_api_request_t request;
    int remember;
} AccountLogin;

static int SDLCALL login_worker(void* data)
{
    AccountLogin* login = data;
    int result = authenticate(&login->request, 0);
    if (result == ACH_ACCOUNT_SIGNED_IN) {
        if (login->remember) {
            if (achievement_credentials_save(username, token)) SDL_SetAtomicInt(&saved_sign_in, 1);
            else SDL_SetAtomicInt(&credential_notice, CREDENTIAL_SAVE_FAILED);
        } else if (achievement_account_has_saved_sign_in()) {
            forget_saved_sign_in();
        }
    }
    SDL_free(login);
    finish_login(result);
    return 0;
}

static int SDLCALL restore_worker(void* unused)
{
    (void)unused;
    AchievementCredentials saved = { 0 };
    int result = ACH_ACCOUNT_SIGNED_OUT;
    if (achievement_credentials_load(&saved)) {
        SDL_SetAtomicInt(&saved_sign_in, 1);
        rc_api_request_t request = { 0 };
        rc_api_login_request_t login = { .username = saved.username, .api_token = saved.token };
        int initialized = rc_api_init_login_request(&request, &login);
        if (initialized == RC_OK) result = authenticate(&request, 1);
        else rc_api_destroy_request(&request);
        if (result == ACH_ACCOUNT_SIGNED_IN && (strcmp(username, saved.username) || strcmp(token, saved.token)) &&
            !achievement_credentials_save(username, token)) {
            SDL_SetAtomicInt(&credential_notice, CREDENTIAL_SAVE_FAILED);
        }
    }
    achievement_account_clear(&saved, sizeof saved);
    finish_login(result);
    return 0;
}

void achievement_account_restore(void)
{
    int current = achievement_account_state();
    if (achievement_account_remember_unavailable_reason() || current == ACH_ACCOUNT_SIGNING_IN ||
        current == ACH_ACCOUNT_SIGNING_OUT || current == ACH_ACCOUNT_SIGNED_IN) return;
    SDL_SetAtomicInt(&credential_notice, CREDENTIAL_NOTICE_NONE);
    SDL_SetAtomicInt(&state, ACH_ACCOUNT_SIGNING_IN);
    SDL_Thread* worker = SDL_CreateThread(restore_worker, "achievement-restore", NULL);
    if (worker) SDL_DetachThread(worker);
    else SDL_SetAtomicInt(&state, ACH_ACCOUNT_SIGNED_OUT);
}

void achievement_account_login(const char* name, const char* password, int remember)
{
    int current = achievement_account_state();
    if (current == ACH_ACCOUNT_SIGNING_IN || current == ACH_ACCOUNT_SIGNING_OUT ||
        current == ACH_ACCOUNT_SIGNED_IN || !*name || !*password) return;
    SDL_SetAtomicInt(&credential_notice, CREDENTIAL_NOTICE_NONE);
    AccountLogin* login = SDL_calloc(1, sizeof *login);
    if (login) {
        rc_api_login_request_t params = { .username = name, .password = password };
        login->remember = remember && !achievement_account_remember_unavailable_reason();
        if (rc_api_init_login_request(&login->request, &params) == RC_OK) {
            SDL_SetAtomicInt(&state, ACH_ACCOUNT_SIGNING_IN);
            SDL_Thread* worker = SDL_CreateThread(login_worker, "achievement-login", login);
            if (worker) {
                SDL_DetachThread(worker);
                return;
            }
        }
        if (login->request.post_data)
            achievement_account_clear((void*)login->request.post_data, (unsigned)strlen(login->request.post_data));
        rc_api_destroy_request(&login->request);
        SDL_free(login);
    }
    SDL_SetAtomicInt(&state, ACH_ACCOUNT_UNAVAILABLE);
}

typedef struct SyncAccount {
    uint64_t unlocks;
    char username[sizeof username];
    char token[sizeof token];
} SyncAccount;

static const char* sync_result_text(int result);

static int sync_unlock_worker(void* userdata)
{
    SyncAccount* account = userdata;
    char reply[REPLY_CAPACITY];
    rc_api_request_t request = { 0 };
    rc_api_start_session_request_t session = {
        .username = account->username, .api_token = account->token,
        .game_id = VERONICA_ID, .game_hash = veronica_us_hash, .hardcore = 0
    };
    size_t length = send_request(&request, rc_api_init_start_session_request(&request, &session), reply, sizeof reply);
    rc_api_server_response_t server = { reply, length, 200 };
    rc_api_start_session_response_t opened = { 0 };
    int ready = length && rc_api_process_start_session_server_response(&opened, &server) == RC_OK &&
                opened.response.succeeded;
    for (unsigned i = 0; i < ACHIEVEMENT_TEST_COUNT; ++i) {
        if (!(account->unlocks & (UINT64_C(1) << i))) continue;
        unsigned id = achievement_ids[i];
        int result = SYNC_FAILED;
        if (ready) {
            for (unsigned j = 0; j < opened.num_unlocks; ++j) {
                if (opened.unlocks[j].achievement_id == id) result = SYNC_ALREADY_EARNED;
            }
            for (unsigned j = 0; j < opened.num_hardcore_unlocks; ++j) {
                if (opened.hardcore_unlocks[j].achievement_id == id) result = SYNC_ALREADY_EARNED;
            }
            if (result != SYNC_ALREADY_EARNED) {
                rc_api_award_achievement_request_t award = {
                    .username = account->username, .api_token = account->token,
                    .achievement_id = id, .game_hash = veronica_us_hash, .hardcore = 0
                };
                server.body_length = send_request(&request, rc_api_init_award_achievement_request(&request, &award), reply, sizeof reply);
                if (server.body_length) {
                    rc_api_award_achievement_response_t awarded;
                    int parsed = rc_api_process_award_achievement_server_response(&awarded, &server);
                    if (parsed == RC_OK && awarded.response.succeeded && awarded.awarded_achievement_id == id) {
                        result = SYNC_CONFIRMED;
                    }
                    rc_api_destroy_award_achievement_response(&awarded);
                }
            }
        }
        if (result == SYNC_CONFIRMED || result == SYNC_ALREADY_EARNED) {
            __atomic_fetch_or(&account_unlocks, UINT64_C(1) << i, __ATOMIC_RELAXED);
        }
        host_log("achievement sync: %u: %s\n", id, sync_result_text(result));
        SDL_SetAtomicInt(&sync_results[i], result);
    }
    if (length) rc_api_destroy_start_session_response(&opened);
    achievement_account_clear(account, sizeof *account);
    SDL_free(account);
    achievement_account_clear(reply, sizeof reply);
    return 0;
}

void achievement_account_submit_unlocks(uint64_t unlocks)
{
    uint64_t pending = 0;
    int signed_in = achievement_account_state() == ACH_ACCOUNT_SIGNED_IN;
    for (unsigned i = 0; i < ACHIEVEMENT_TEST_COUNT; ++i) {
        if (!(unlocks & (UINT64_C(1) << i)) || SDL_GetAtomicInt(&sync_results[i]) != SYNC_IDLE) continue;
        SDL_SetAtomicInt(&sync_results[i], signed_in ? SYNC_PENDING : SYNC_SIGN_IN_FIRST);
        if (signed_in) pending |= UINT64_C(1) << i;
    }
    if (!pending) return;
    SyncAccount* account = SDL_malloc(sizeof *account);
    if (account) {
        account->unlocks = pending;
        SDL_strlcpy(account->username, username, sizeof account->username);
        SDL_strlcpy(account->token, token, sizeof account->token);
        SDL_Thread* worker = SDL_CreateThread(sync_unlock_worker, "achievement-sync", account);
        if (worker) {
            SDL_DetachThread(worker);
            return;
        }
        achievement_account_clear(account, sizeof *account);
        SDL_free(account);
    }
    for (unsigned i = 0; i < ACHIEVEMENT_TEST_COUNT; ++i) {
        if (pending & (UINT64_C(1) << i)) SDL_SetAtomicInt(&sync_results[i], SYNC_FAILED);
    }
}

static const char* sync_result_text(int result)
{
    switch (result) {
    case SYNC_PENDING: return "Syncing to RetroAchievements...";
    case SYNC_CONFIRMED: return "RetroAchievements confirmed the Casual unlock.";
    case SYNC_ALREADY_EARNED: return "Already earned on this account.";
    case SYNC_FAILED: return "Casual unlock could not be confirmed.";
    case SYNC_SIGN_IN_FIRST: return "Sign in before earning this achievement to sync it.";
    default: return NULL;
    }
}

