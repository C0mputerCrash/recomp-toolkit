# Experimental offline native FXO replay

The Windows D3DX compiler emits legacy Direct3D effect bytecode, not native
GPU machine code. A portable renderer can consume the same FXO bytes, but a
platform without the Windows compiler may be unable to compile the original
effect source (for example unsupported effect state-block syntax).

This is a read-only experiment using the existing RKFXO001 disk cache format.
It is not a complete replacement compiler, shader translator or GPU cache.

1. On a Windows host with the native compiler, use a dedicated existing
   private directory, RECOMP_D3DX_EFFECT_CACHE=1,
   RECOMP_D3DX_EFFECT_CACHE_DIR=<directory>,
   RECOMP_D3DX_EFFECT_CACHE_ID=<unique producer identity>,
   RECOMP_D3DX_FORCE_VKD3D=0 and RECOMP_D3DX_SM2_RECOVERY=1.
   Keep the original game/profile separate. Exercise representative paths
   and record compiler version, toolkit revision, shader model and settings.
2. On the same or another host, explicitly set RECOMP_D3DX_NATIVE_FXO_REPLAY=1,
   RECOMP_D3DX_NATIVE_FXO_REPLAY_DIR to that directory, and
   RECOMP_D3DX_NATIVE_FXO_REPLAY_ID to the exact producer identity.
   For an isolated test disable the regular effect cache. Replay mode avoids
   the native compiler even on Windows, so it can be tested today. A hit
   requires the exact preprocessed input, merged flags, native backend tag
   and producer identity. On miss, use the normal portable compiler; errors
   remain errors. Replay mode disables the ordinary disk cache, even when
   its process-local cache is enabled, so fallback compilation cannot evict
   native replay slots. Keep replay inputs separate from writable caches.
3. Enable RECOMP_D3DX_TRACE_SOURCE=1 for hit/miss counts and source IDs.
   Compare a Windows native run, forced portable run, and replay run using
   the same save/input/settings and fresh game FXO profile state. A hit is
   not proof that the resulting effect draws correctly.

FORCE_VKD3D=1 and SM2_RECOVERY=0 take precedence over replay; the latter
prevents reusing effects that may have been promoted to ps_3_0. Invalid replay
configuration is an explicit error. Default behavior is unchanged.

Only use bytecode from your own known local compiler runs. Cache checksums
detect accidental corruption, not authenticity. The existing bounded cache
uses 128 direct-mapped slots, so collisions can evict needed effects; do not
assume full coverage. Preprocessing and guest include callbacks still run;
this cannot fix missing source includes. New techniques/flags/settings can
miss. Cache files contain preprocessed source and must remain private/local;
do not commit or distribute them, or package them with a port.

This experiment is independent of the Horizon SDK, platform layer and
renderer; test on Windows before attempting a Switch game build.
