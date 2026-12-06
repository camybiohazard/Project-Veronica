#include "achievement_badges.h"
#include "achievement_test.h"
#include <SDL3/SDL.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#endif

#define BADGE_HOST "media.retroachievements.org"
#define BADGE_AGENT "ProjectVeronica achievement badges"
enum { BADGE_CAPACITY = 128 * 1024, MAX_BADGE_DIMENSION = 256 };
static void* decoded_badges[ACHIEVEMENT_TEST_COUNT];
static bool requested[ACHIEVEMENT_TEST_COUNT];

static size_t fetch_png(const char* name, unsigned char* data)
{
#ifdef _WIN32
    HINTERNET session = WinHttpOpen(L"" BADGE_AGENT, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    HINTERNET connection = NULL, request = NULL;
    DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    DWORD status, status_size = sizeof status;
    size_t length = 0;
    WCHAR path[64];
    if (!session || !WinHttpSetTimeouts(session, 2000, 3000, 3000, 4000)) goto done;
    connection = WinHttpConnect(session, L"" BADGE_HOST, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!connection || swprintf(path, SDL_arraysize(path), L"/Badge/%hs.png", name) < 0) goto done;
    request = WinHttpOpenRequest(connection, L"GET", path, NULL, NULL, NULL, WINHTTP_FLAG_SECURE);
    if (!request || !WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof redirects) ||
        !WinHttpSendRequest(request, NULL, 0, NULL, 0, 0, 0) || !WinHttpReceiveResponse(request, NULL) ||
        !WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             NULL, &status, &status_size, NULL) || status != 200) goto done;
    while (length < BADGE_CAPACITY) {
        DWORD received;
        if (!WinHttpReadData(request, data + length, (DWORD)(BADGE_CAPACITY - length), &received)) {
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
    return length < BADGE_CAPACITY ? length : 0;
#else
    char url[96];
    SDL_snprintf(url, sizeof url, "https://" BADGE_HOST "/Badge/%s.png", name);
    const char* args[] = { "curl", "-q", "--silent", "--fail", "--max-time", "5",
                          "--max-filesize", "131072", "--proto", "=https",
                          "--user-agent", BADGE_AGENT, url, NULL };
    SDL_Process* process = SDL_CreateProcess(args, true);
    if (!process) return 0;
    size_t length = 0;
    int status;
    void* body = SDL_ReadProcess(process, &length, &status);
    if (body && status == 0 && length < BADGE_CAPACITY) SDL_memcpy(data, body, length);
    else length = 0;
    SDL_free(body);
    SDL_DestroyProcess(process);
    return length;
#endif
}

static int SDLCALL load_badge(void* userdata)
{
    unsigned index = (unsigned)(uintptr_t)userdata;
    unsigned char* data = SDL_malloc(BADGE_CAPACITY);
    if (!data) return 0;
    const size_t length = fetch_png(achievement_test_badge_name(index), data);
    static const unsigned char ihdr[] = { 137, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R' };
    /* Check dimensions before the PNG decoder allocates its pixel buffer. */
    if (length >= 24 && SDL_memcmp(ihdr, data, sizeof ihdr) == 0) {
        Uint32 w, h;
        SDL_memcpy(&w, data + 16, sizeof w);
        SDL_memcpy(&h, data + 20, sizeof h);
        w = SDL_Swap32BE(w);
        h = SDL_Swap32BE(h);
        if (w && h && w <= MAX_BADGE_DIMENSION && h <= MAX_BADGE_DIMENSION) {
            SDL_IOStream* stream = SDL_IOFromConstMem(data, length);
            SDL_Surface* png = stream ? SDL_LoadPNG_IO(stream, true) : NULL;
            SDL_Surface* rgba = png ? SDL_ConvertSurface(png, SDL_PIXELFORMAT_RGBA32) : NULL;
            SDL_DestroySurface(png);
            SDL_SetAtomicPointer(&decoded_badges[index], rgba);
        }
    }
    SDL_free(data);
    return 0;
}

SDL_Surface* achievement_badge_take(unsigned index)
{
    if (!requested[index]) {
        requested[index] = true;
        const char* name = achievement_test_badge_name(index);
        if (*name && name[strspn(name, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-")] == '\0') {
            SDL_Thread* worker = SDL_CreateThread(load_badge, "achievement-badge", (void*)(uintptr_t)index);
            if (worker) SDL_DetachThread(worker);
        }
    }
    return SDL_SetAtomicPointer(&decoded_badges[index], NULL);
}
