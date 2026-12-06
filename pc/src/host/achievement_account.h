#pragma once
#include "achievement_test.h"

#ifdef __cplusplus
extern "C" {
#endif

enum AchievementAccountState {
    ACH_ACCOUNT_SIGNED_OUT,
    ACH_ACCOUNT_SIGNING_IN,
    ACH_ACCOUNT_SIGNED_IN,
    ACH_ACCOUNT_SIGNING_OUT,
    ACH_ACCOUNT_REJECTED,
    ACH_ACCOUNT_UNAVAILABLE
};

enum { ACHIEVEMENT_ACCOUNT_LIST_COUNT = ACHIEVEMENT_TEST_COUNT };
extern const enum AchievementTest achievement_account_list[ACHIEVEMENT_ACCOUNT_LIST_COUNT];
extern const char* const achievement_titles[ACHIEVEMENT_TEST_COUNT];
extern const char* const achievement_descriptions[ACHIEVEMENT_TEST_COUNT];
const char* achievement_account_list_title(enum AchievementTest achievement);
void achievement_account_open(void);         /* native menu requests the keyboard sign-in panel */
int achievement_account_take_open(void);
int achievement_account_state(void);
const char* achievement_account_username(void);
int achievement_account_unlock_state(enum AchievementTest achievement); /* -1 unknown, 0 locked, 1 unlocked */
uint64_t achievement_account_new_unlocks(uint64_t unlocks); /* remove awards already known to the signed-in account */
int achievement_account_can_logout(void);
const char* achievement_account_remember_unavailable_reason(void);
int achievement_account_has_saved_sign_in(void);
const char* achievement_account_credential_notice(void);
void achievement_account_login(const char* username, const char* password, int remember);
void achievement_account_restore(void);
void achievement_account_forget(void);
void achievement_account_logout(void);
void achievement_account_clear(void* data, unsigned size);
void achievement_account_submit_unlocks(uint64_t unlocks);

#ifdef __cplusplus
}
#endif
