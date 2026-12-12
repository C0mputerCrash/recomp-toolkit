# D3D9 driver pipeline cache

The existing Android app-private pipeline cache is also available as an explicit
developer experiment on native Windows and Linux when the selected adapter
supports wgpu's PIPELINE_CACHE feature. It is not enabled by default on desktop.

Set RECOMP_D3D9_TRUSTED_PIPELINE_CACHE=1 and RECOMP_D3D9_PIPELINE_CACHE to an
absolute filename in an existing dedicated directory owned by the current
user, writable only by that user. Never supply downloaded, guest-controlled,
shared, or otherwise untrusted driver cache files. The cache uses opaque
wgpu data, which must originate from PipelineCache::get_data; the checksum
is only for accidental corruption and does not authenticate the file.
The Android host continues to supply its private cache path.

Both synchronous and asynchronous D3D9 pipeline creation use the same cache.
Only a successful validated creation marks it dirty. A dirty cache is saved
at most every ten seconds at frame boundaries; abrupt exit before the next
save may lose the latest entries. The file is capped at 32 MiB of driver
payload plus a small versioned envelope. It is written via an exclusive
temporary file and replacement rename. Old raw files, other adapter or
renderer build identities, partial files and checksum failures are misses.
A crash can leave an unused temporary file; remove it only when no writer
is active. The cache is not installed with the game and is not portable
between devices or driver builds.

For a cold/warm A/B, use an otherwise identical headless build, same adapter,
same save, same input and renderer mode. Cold means the dedicated cache file
does not exist. Look for "driver pipeline cache loaded N bytes" and
"driver pipeline cache saved N bytes"; a nonzero load means bytes were
provided to the backend, not proof the driver actually reused compilation.
Measure pipeline creation time and uninstrumented end-to-end timings
separately. Desktop drivers may already cache internally.

The regression module driver_cache_file_tests checks exact identity,
corruption, bounded reads, replacement and concurrent writes. The additional
GPU fixture exercises validated worker pipeline creation and round-trip of
real wgpu cache bytes when the adapter supports the feature and returns data.
