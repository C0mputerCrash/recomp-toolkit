# Combined Switch host probe

The standalone target links the actual Switch VM, thread and SD descriptor
implementations with SDL2/Mesa in a single NRO. It needs no game assets or
generated x86 code. Build in the established devkitPro environment:

    python tools/build.py --target switch-host-probe --build-root build/switch-host-combined --jobs 2

The existing graphics-only target is still separate. The combined build
writes a fresh switch-host-probe/build-* directory with
recomp-switch-host-probe.nro, ELF, CMakeCache.txt and build.json, including
the hashes of all explicit source files and the NRO.

Run only in application mode, in isolation. The report is
sdmc:/switch/recomp-probe/host-combined-latest.txt. It is flushed after
each result; preserve even a partial report after an abort.

Sequence:
1. Allocate and zero the 1280 MiB VM arena using os_vm_reserve; sample
   first/last word of every page, then stamp distinct markers.
2. With the arena held, allocate a 512 MiB malloc host witness and
   stamp first/last words of every complete allocation-relative 4 KiB
   interval.
3. With both held, initialize SDL2 and a GL 3.3 core context; allocate
   four independent 2048x2048 RGBA8 textures (64 MiB nominal storage)
   and clear them through an FBO.
4. Keep every texture live while a real default-stack OS worker performs
   exclusive 4 KiB SD file write/flush/stat/seek/read/cleanup and a
   synthetic store inside the arena. Read back the four independently
   cleared textures, join the worker, verify identity, guest store and
   both sets of page markers before releasing GL resources.
5. Blit the final texture to the drawable (yellow), submit swap, destroy
   GL/SDL, reverify both allocations and free them.

This is a bounded co-residency experiment. The page sampling tests
independence, not every byte; the texture payload is nominal, not
measured GPU-resident memory; kernel total/used do not measure free
malloc bytes inside the loader's mapped heap. The witness is not actual
game code, asset, audio or renderer working-set memory. One worker and
four render targets are not the complete runtime. The test does not
exercise generated code, PE/DLL loading, shader translation or SDL audio.
A successful result does not establish a full game budget or FPS.
No physical mapping syscalls, clock changes, save files, or automatic
deployment. A failure is an actual integration finding, not grounds
for changing the selected guest layout without further evidence.
