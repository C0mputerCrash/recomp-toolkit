#pragma once

// Switch operation mode and optional sys-clk overrides. All calls except
// shutdown run on the host's main thread.
void switch_system_init(const char *app_dir, void (*log)(const char *, ...));
void switch_system_poll();
void switch_system_shutdown();
bool switch_system_docked();
bool switch_system_profile_enabled();
bool switch_system_exit_requested();
void switch_system_first_present();
void switch_system_profile_status();
