#pragma once
#include <stdbool.h>

typedef struct {
    char username[64];
    char token[256];
} AchievementCredentials;

/* These operations may block on the system keyring. Call from a worker. */
bool achievement_credentials_load(AchievementCredentials* credentials);
bool achievement_credentials_save(const char* username, const char* token);
bool achievement_credentials_remove(void);
const char* achievement_credentials_unavailable_reason(void);
