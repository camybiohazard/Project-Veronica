#include "achievement_account.h"
#include <SDL3/SDL.h>
#include <rc_api_user.h>
#include <rc_api_runtime.h>
extern void host_log(const char* fmt, ...);
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#endif

enum { SYNC_IDLE, SYNC_PENDING, SYNC_CONFIRMED, SYNC_ALREADY_EARNED, SYNC_FAILED, SYNC_SIGN_IN_FIRST };
enum { VERONICA_ID = 1303 };
static SDL_AtomicInt state, sync_results[ACHIEVEMENT_TEST_COUNT];
static SDL_AtomicU32 account_unlocks;
static SDL_AtomicInt history_available, open_requested;
static char username[64], token[256];

const enum AchievementTest achievement_account_list[ACHIEVEMENT_ACCOUNT_LIST_COUNT] = {
    ACHIEVEMENT_TEST_MONSTER, ACHIEVEMENT_TEST_STEVE, ACHIEVEMENT_TEST_M100P, ACHIEVEMENT_TEST_DOG_MONSTER,
    ACHIEVEMENT_TEST_USER_GUIDE, ACHIEVEMENT_TEST_ROASTED_STEVE, ACHIEVEMENT_TEST_THANK_YOU_LADY,
    ACHIEVEMENT_TEST_SIDE_PACK, ACHIEVEMENT_TEST_BIOHAZARD_CARD, ACHIEVEMENT_TEST_GULP_WORM,
    ACHIEVEMENT_TEST_BOW_GUN, ACHIEVEMENT_TEST_CALM_DOWN_LADY, ACHIEVEMENT_TEST_LITTLE_BOY,
    ACHIEVEMENT_TEST_DEPEND_ON_ME, ACHIEVEMENT_TEST_GRENADE_LAUNCHER, ACHIEVEMENT_TEST_BIOHAZARD_EXTERMINATOR,
    ACHIEVEMENT_TEST_NOT_THIS_TIME, ACHIEVEMENT_TEST_SILVER_KEY, ACHIEVEMENT_TEST_GOOD_DOCTOR,
    ACHIEVEMENT_TEST_GHOST, ACHIEVEMENT_TEST_BRIDGE, ACHIEVEMENT_TEST_TYRANT_PASSAGE,
    ACHIEVEMENT_TEST_FINALLY_OVER, ACHIEVEMENT_TEST_NO_TIME_TO_EXPLAIN
};

const char* const achievement_titles[ACHIEVEMENT_TEST_COUNT] = {
    "Wait, Don't Shoot", "M-100P", "It's a Monster", "Roasted Steve", "Thank You Lady", "Dog Monster",
    "User Guide", "Side Pack", "Biohazard Card", "Gulp Worm", "Bow Gun", "Calm Down Lady, I'm Here",
    "Little Boy", "See? You Can Depend On Me", "Grenade Launcher", "Biohazard Exterminator",
    "Not This Time Monster", "Silver Key", "The Good Doctor", "I'm Ghost", "Bridge",
    "Tyrant Passage", "It's Finally Over", "No Time To Explain"
};

void achievement_account_open(void) { SDL_SetAtomicInt(&open_requested, 1); }
int achievement_account_take_open(void) { return SDL_SetAtomicInt(&open_requested, 0); }

int achievement_account_state(void) { return SDL_GetAtomicInt(&state); }
const char* achievement_account_username(void) { return username; }

void achievement_account_clear(void* data, unsigned size)
{
    volatile unsigned char* bytes = data;
    while (size--) *bytes++ = 0;
}

int achievement_account_unlock_state(enum AchievementTest achievement)
{
    if (achievement_account_state() != ACH_ACCOUNT_SIGNED_IN) return -1;
    if (SDL_GetAtomicU32(&account_unlocks) & (1u << achievement)) return 1;
    return SDL_GetAtomicInt(&history_available) ? 0 : -1;
}

int achievement_account_can_logout(void)
{
    for (unsigned i = 0; i < ACHIEVEMENT_TEST_COUNT; ++i) {
        if (SDL_GetAtomicInt(&sync_results[i]) == SYNC_PENDING) return 0;
    }
    return 1;
}

void achievement_account_logout(void)
{
    if (achievement_account_state() != ACH_ACCOUNT_SIGNED_IN || !achievement_account_can_logout()) return;
    achievement_account_clear(token, sizeof token);
    username[0] = 0;
    SDL_SetAtomicInt(&history_available, 0);
    SDL_SetAtomicU32(&account_unlocks, 0);
    for (unsigned i = 0; i < ACHIEVEMENT_TEST_COUNT; ++i) SDL_SetAtomicInt(&sync_results[i], SYNC_IDLE);
    SDL_SetAtomicInt(&state, ACH_ACCOUNT_SIGNED_OUT);
}

#define LOGIN_HOST "retroachievements.org"
#define LOGIN_PATH "/dorequest.php"
#define LOGIN_AGENT "ProjectVeronica/" RECVX_VERSION " rcheevos/12.5.0"
#define REPLY_CAPACITY 16384

#ifdef _WIN32
static size_t post_connect(const char* payload, char* reply)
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
    while (length < REPLY_CAPACITY) {
        if (!WinHttpReadData(request, reply + length, (DWORD)(REPLY_CAPACITY - length), &received)) {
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
    return length < REPLY_CAPACITY ? length : 0;
}
#else
static size_t post_connect(const char* payload, char* reply)
{
    const char* args[] = {
        "curl", "-q", "--silent", "--max-time", "12", "--max-filesize", "16384",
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
    if (body && length && length < REPLY_CAPACITY && sent == strlen(payload) && exit_code == 0) {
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

static size_t send_sync_request(rc_api_request_t* request, int initialized, char* reply)
{
    size_t length = initialized == RC_OK ? post_connect(request->post_data, reply) : 0;
    if (request->post_data) achievement_account_clear((void*)request->post_data, (unsigned)strlen(request->post_data));
    rc_api_destroy_request(request);
    return length;
}

/* Account history is read-only. The two lists also cover accounts that
   earned some achievements in Hardcore before using the native port. */
static int fetch_unlocks(unsigned hardcore, unsigned* mask)
{
    rc_api_request_t request = { 0 };
    rc_api_fetch_user_unlocks_request_t query = {
        .username = username, .api_token = token, .game_id = VERONICA_ID, .hardcore = hardcore
    };
    char reply[REPLY_CAPACITY];
    size_t length = send_sync_request(&request, rc_api_init_fetch_user_unlocks_request(&request, &query), reply);
    if (!length) return 0;
    rc_api_server_response_t server = { reply, length, 200 };
    rc_api_fetch_user_unlocks_response_t history;
    int ok = rc_api_process_fetch_user_unlocks_server_response(&history, &server) == RC_OK && history.response.succeeded;
    if (ok) {
        for (unsigned i = 0; i < history.num_achievement_ids; ++i) {
            for (unsigned j = 0; j < ACHIEVEMENT_TEST_COUNT; ++j) {
                if (history.achievement_ids[i] == achievement_ids[j]) *mask |= 1u << j;
            }
        }
    }
    rc_api_destroy_fetch_user_unlocks_response(&history);
    return ok;
}

/* Password and token are confined to this process. Only the worker handles the
   request, and it publishes the result after clearing the password and POST body. */
static int login_worker(void* data)
{
    rc_api_request_t* request = data;
    char reply[REPLY_CAPACITY];
    size_t length = post_connect(request->post_data, reply);
    achievement_account_clear((void*)request->post_data, (unsigned)strlen(request->post_data));
    rc_api_destroy_request(request);
    SDL_free(request);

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
            achievement_account_clear((void*)login.api_token, (unsigned)strlen(login.api_token));
            result = ACH_ACCOUNT_SIGNED_IN;
            host_log("achievement account: sign-in verified by RetroAchievements\n");
        } else if (login.response.error_message) {
            result = ACH_ACCOUNT_REJECTED;
        }
        rc_api_destroy_login_response(&login);
    }
    achievement_account_clear(reply, sizeof reply);
    if (result == ACH_ACCOUNT_SIGNED_IN) {
        unsigned mask = 0;
        int casual = fetch_unlocks(0, &mask);
        int hardcore = fetch_unlocks(1, &mask);
        SDL_SetAtomicInt(&history_available, casual && hardcore);
        SDL_SetAtomicU32(&account_unlocks, mask);
        host_log("achievement account: unlock history %s\n", casual && hardcore ? "loaded" : "incomplete");
    }
    SDL_SetAtomicInt(&state, result);
    return 0;
}

void achievement_account_login(const char* name, const char* password)
{
    int current = achievement_account_state();
    if (current == ACH_ACCOUNT_SIGNING_IN || current == ACH_ACCOUNT_SIGNED_IN || !*name || !*password) return;
    rc_api_request_t* request = SDL_calloc(1, sizeof *request);
    if (request) {
        rc_api_login_request_t login = { .username = name, .password = password };
        if (rc_api_init_login_request(request, &login) == RC_OK) {
            SDL_SetAtomicInt(&state, ACH_ACCOUNT_SIGNING_IN);
            SDL_Thread* worker = SDL_CreateThread(login_worker, "achievement-login", request);
            if (worker) {
                SDL_DetachThread(worker);
                return;
            }
        }
        if (request->post_data) achievement_account_clear((void*)request->post_data, (unsigned)strlen(request->post_data));
        rc_api_destroy_request(request);
        SDL_free(request);
    }
    SDL_SetAtomicInt(&state, ACH_ACCOUNT_UNAVAILABLE);
}

static const char veronica_us_hash[] = "ec3f6f87e668ded23eafaabda8576f48";

typedef struct SyncAccount {
    unsigned unlocks;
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
    size_t length = send_sync_request(&request, rc_api_init_start_session_request(&request, &session), reply);
    rc_api_server_response_t server = { reply, length, 200 };
    rc_api_start_session_response_t opened = { 0 };
    int ready = length && rc_api_process_start_session_server_response(&opened, &server) == RC_OK &&
                opened.response.succeeded;
    for (unsigned i = 0; i < ACHIEVEMENT_TEST_COUNT; ++i) {
        if (!(account->unlocks & (1u << i))) continue;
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
                server.body_length = send_sync_request(&request, rc_api_init_award_achievement_request(&request, &award), reply);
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
            Uint32 mask;
            do { mask = SDL_GetAtomicU32(&account_unlocks); }
            while (!SDL_CompareAndSwapAtomicU32(&account_unlocks, mask, mask | (1u << i)));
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

void achievement_account_submit_unlocks(unsigned unlocks)
{
    unsigned pending = 0;
    int signed_in = achievement_account_state() == ACH_ACCOUNT_SIGNED_IN;
    for (unsigned i = 0; i < ACHIEVEMENT_TEST_COUNT; ++i) {
        if (!(unlocks & (1u << i)) || SDL_GetAtomicInt(&sync_results[i]) != SYNC_IDLE) continue;
        SDL_SetAtomicInt(&sync_results[i], signed_in ? SYNC_PENDING : SYNC_SIGN_IN_FIRST);
        if (signed_in) pending |= 1u << i;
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
        if (pending & (1u << i)) SDL_SetAtomicInt(&sync_results[i], SYNC_FAILED);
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

