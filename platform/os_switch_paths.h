#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Called once by the Switch host before runtime workers start. Both paths
// must exist on SD: executable is a regular file, writable_root a directory.
// The host creates the directory and chooses the per-installation location.
int os_switch_configure_paths(const char *executable, const char *writable_root);

#ifdef __cplusplus
}
#endif
