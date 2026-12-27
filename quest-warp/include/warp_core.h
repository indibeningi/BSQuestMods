// The interface of the Rust core (core/src/ffi.rs).
#pragma once
#include <cstdint>

extern "C" {

enum QwMessage : int32_t {
    QW_NONE = 0,
    QW_REGISTERING = 1,
    QW_REGISTERED = 2,
    QW_REGISTER_FAILED = 3,
    QW_TESTING = 4,
    QW_TEST_PASSED = 5,
    QW_TEST_FAILED = 6,
    QW_BAD_ACCOUNT = 7,
    QW_HOOK_FAILED = 8,
};

struct QwStatus {
    uint8_t enabled, fallback, has_account, hooked, busy, kill_switch, udp_guarded;
    int32_t message;
    uint64_t through_warp, direct, failed, active, sent, received;
    char server[64];
    char detail[192];
    char failure[128];
};

int qw_start(const char* directory);
void qw_set_enabled(int value);
void qw_set_fallback(int value);
void qw_set_kill_switch(int value);
void qw_register();
void qw_test();
void qw_status(QwStatus* status);
}
