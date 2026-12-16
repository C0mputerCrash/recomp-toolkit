#include "../dx.h"
#include "../d3d_bridge_helpers.h"
#include "../../runtime/memory.h"
#include "../../runtime/win32.h"
#include "guest_abi.h"

#include <csignal>
#include <cstdio>
#if defined(_WIN32)
#include <crtdbg.h>
#include <cstdlib>
#endif

static void check(bool ok, const char *name) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s\n", name);
    }
}

static uint32_t create_device_fixture(uint32_t factory) {
    uint32_t wc = sc(0x400), name = sc(0x480), present = sc(0x380);
    gm_zero(wc, 40);
    wr32(wc + 4, tramp("USER32.dll", "DefWindowProcA"));
    gm_put_str(name, "D3d9NativeFixture", 32);
    wr32(wc + 36, name);
    check(call_shim(tramp("USER32.dll", "RegisterClassA"), {wc}) != 0, "register window class");
    uint32_t window = call_shim(tramp("USER32.dll", "CreateWindowExA"),
                                {0, name, name, 0x80000000u, 0, 0, 64, 64, 0, 0, 0, 0});
    check(window != 0, "create guest window");
    gm_zero(present, 56);
    wr32(present, 64);     // BackBufferWidth
    wr32(present + 4, 64); // BackBufferHeight
    wr32(present + 8, 21); // D3DFMT_A8R8G8B8
    wr32(present + 12, 1); // BackBufferCount
    wr32(present + 24, 1); // SwapEffect = DISCARD
    wr32(present + 28, window);
    wr32(present + 32, 1);  // Windowed
    wr32(present + 36, 1);  // EnableAutoDepthStencil
    wr32(present + 40, 75); // D3DFMT_D24S8
    wr32(sc(0x3c0), 0);
    check(call_method(factory, 16, {0, 1, window, 0x40, present, sc(0x3c0)}) == 0,
          "native CreateDevice");
    return rd32(sc(0x3c0));
}

int main() {
#if defined(_WIN32)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    std::signal(SIGABRT, [](int) { std::_Exit(3); });
#endif
    mem_init();
    imports_init();
    win32_init(".");
    dx_register_shims();
    g_stack_top = STACK_TOP - 0x1000;
    g_scratch = heap_alloc(16384, true, 16);
    cpu_reset();

    const uint32_t factory = call_shim(tramp("d3d9.dll", "Direct3DCreate9"), {32});
    check(factory != 0, "Direct3DCreate9");
    if (!factory)
        return 1;

    // IDirect3D9::CheckDeviceFormat (slot 10), RT and sampled textures.
    for (uint32_t format = 111; format <= 116; ++format) {
        check(call_method(factory, 10, {0, 1, 22, 1, 3, format}) == 0,
              "float render-target texture format");
        check(call_method(factory, 10, {0, 1, 22, 0, 3, format}) == 0,
              "float sampled texture format");
    }
    check(call_method(factory, 10, {0, 1, 22, 1, 3, 999}) == 0x8876086au,
          "unsupported RT format still returns D3DERR_NOTAVAILABLE");
    const uint32_t dev = create_device_fixture(factory);
    check(dev != 0, "device handle non-zero");
    if (!dev)
        return 1;

    // Vertex buffer: CreateVertexBuffer (slot 26) -> Lock (slot 11) -> Unlock (slot 12)
    wr32(sc(0x500), 0);
    check(call_method(dev, 26, {64, 0, 0, 1, sc(0x500), 0}) == 0, "CreateVertexBuffer");
    const uint32_t vb = rd32(sc(0x500));
    check(vb != 0, "vertex buffer non-zero");
    if (vb) {
        wr32(sc(0x504), 0);
        check(call_method(vb, 11, {0, 64, sc(0x504), 0}) == 0, "VB::Lock");
        const uint32_t ptr = rd32(sc(0x504));
        check(ptr != 0, "VB::Lock returned guest pointer");
        if (ptr)
            wr32(ptr, 0x12345678u);
        check(call_method(vb, 12, {}) == 0, "VB::Unlock");
        check(call_method(vb, 2, {}) == 0, "VB::Release");
    }

    // 2D Texture: CreateTexture (slot 23) -> LockRect (slot 19) -> UnlockRect (slot 20)
    wr32(sc(0x510), 0);
    check(call_method(dev, 23, {4, 4, 2, 0, 21, 1, sc(0x510), 0}) == 0, "CreateTexture");
    const uint32_t tex = rd32(sc(0x510));
    check(tex != 0, "texture non-zero");
    if (tex) {
        gm_zero(sc(0x520), 8);
        check(call_method(tex, 19, {0, sc(0x520), 0, 0}) == 0, "Texture::LockRect");
        const uint32_t pitch = rd32(sc(0x520));
        const uint32_t bits = rd32(sc(0x524));
        check(pitch == 16 && bits != 0, "Texture::LockRect pitch and bits");
        if (bits)
            wr32(bits, 0xff112233u);
        check(call_method(tex, 20, {0}) == 0, "Texture::UnlockRect");
        check(call_method(tex, 2, {}) == 0, "Texture::Release");
    }

    // Pixel shader: ps_2_0 `mov oC0, c0; end`
    const uint32_t ps_code = sc(0x540);
    wr32(ps_code + 0, 0xffff0200u);  // ps_2_0
    wr32(ps_code + 4, 0x02000001u);  // mov (2 operands)
    wr32(ps_code + 8, 0x800f0800u);  // oC0
    wr32(ps_code + 12, 0xa0e40000u); // c0
    wr32(ps_code + 16, 0x0000ffffu); // end
    wr32(sc(0x560), 0);
    check(call_method(dev, 106, {ps_code, sc(0x560)}) == 0, "CreatePixelShader");
    const uint32_t ps = rd32(sc(0x560));
    check(ps != 0, "pixel shader non-zero");
    if (ps) {
        check(call_method(dev, 107, {ps}) == 0, "SetPixelShader");
        wr32(sc(0x564), 0);
        check(call_method(dev, 108, {sc(0x564)}) == 0 && rd32(sc(0x564)) == ps, "GetPixelShader");
        call_method(ps, 2, {}); // release extra ref from GetPixelShader
        wr32(sc(0x568), 0);
        check(call_method(ps, 4, {0, sc(0x568)}) == 0 && rd32(sc(0x568)) == 20,
              "PS::GetFunction size");
        check(call_method(dev, 107, {0}) == 0, "unbind PixelShader");
        call_method(ps, 2, {});
    }

    // State block: BeginStateBlock (60) -> SetRenderState (57) -> EndStateBlock (61) -> Apply (5)
    check(call_method(dev, 57, {27, 0}) == 0, "SetRenderState ALPHABLEND=0");
    check(call_method(dev, 60, {}) == 0, "BeginStateBlock");
    check(call_method(dev, 57, {27, 1}) == 0, "record ALPHABLEND=1");
    wr32(sc(0x570), 0);
    check(call_method(dev, 61, {sc(0x570)}) == 0, "EndStateBlock");
    const uint32_t sb = rd32(sc(0x570));
    check(sb != 0, "state block non-zero");
    if (sb) {
        check(call_method(dev, 57, {27, 0}) == 0, "reset ALPHABLEND=0");
        check(call_method(sb, 5, {}) == 0, "StateBlock::Apply");
        wr32(sc(0x574), 0);
        check(call_method(dev, 58, {27, sc(0x574)}) == 0 && rd32(sc(0x574)) == 1,
              "GetRenderState ALPHABLEND restored to 1");
        call_method(sb, 2, {});
    }

    // Query: CreateQuery (118, EVENT=8) -> Issue (6) -> GetData (7)
    wr32(sc(0x580), 0);
    check(call_method(dev, 118, {8, sc(0x580)}) == 0, "CreateQuery EVENT");
    const uint32_t q = rd32(sc(0x580));
    check(q != 0, "query non-zero");
    if (q) {
        check(call_method(q, 6, {1}) == 0, "Query::Issue");
        wr32(sc(0x584), 0);
        check(call_method(q, 7, {sc(0x584), 4, 1}) == 0 && rd32(sc(0x584)) == 1, "Query::GetData");
        call_method(q, 2, {});
    }

    // Scene + Clear + Present
    check(call_method(dev, 41, {}) == 0, "BeginScene");
    check(call_method(dev, 43, {0, 0, 1, 0xff102030u, 0x3f800000u, 0}) == 0, "Clear");
    check(call_method(dev, 42, {}) == 0, "EndScene");
    check(call_method(dev, 17, {0, 0, 0, 0}) == 0, "Present");

    call_method(dev, 2, {});
    call_method(factory, 2, {});
    dx_reset();

    std::printf("d3d9_native_dx_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
