#ifndef NX_TEST_FAKE_RUNTIME_H
#define NX_TEST_FAKE_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>

void nx_fake_runtime_reset(void);
void nx_fake_runtime_fail_next_spawn(int32_t child_errno);
void nx_fake_runtime_next_spawn_exit(int32_t exit_code, unsigned running_polls);
void nx_fake_runtime_set_pidfile(int pid);
void nx_fake_runtime_set_notify_ready(int pid);
void nx_fake_runtime_hold_reap_after_signal(bool hold);
int nx_fake_runtime_last_signal(void);
unsigned nx_fake_runtime_spawn_count(void);

#endif
