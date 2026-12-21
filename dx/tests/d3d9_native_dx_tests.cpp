#include "../dx.h"
#include "../d3d_bridge_helpers.h"
#include "../d3dx9_fxo_source_capture.h"
#include "../../runtime/memory.h"
#include "../../runtime/win32.h"
#include "guest_abi.h"
#include "effect_dependency_fixture.h"

#include <csignal>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>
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

static void test_effect_shader_dependencies(uint32_t dev) {
    const uint32_t bytes = heap_alloc(sizeof(effect_dependency_fxo), true, 16);
    check(bytes != 0, "effect fixture allocation");
    if (!bytes)
        return;
    std::memcpy(gm_ptr(bytes), effect_dependency_fxo, sizeof(effect_dependency_fxo));
    wr32(sc(0x600), 0);
    const auto create = tramp("d3dx9_40.dll", "D3DXCreateEffect");
    const auto hr =
        call_shim(create, {dev, bytes, sizeof(effect_dependency_fxo), 0, 0, 0, 0, sc(0x600), 0});
    check(hr == 0, "create synthetic effect");
    const uint32_t fx = rd32(sc(0x600));
    if (hr || !fx)
        return;
    gm_put_str(sc(0x620), "offset", 32);
    gm_put_str(sc(0x660), "tint", 32);
    const uint32_t offset = call_method(fx, 9, {0, sc(0x620)});
    const uint32_t tint = call_method(fx, 9, {0, sc(0x660)});
    gm_put_str(sc(0x680), "image", 32);
    const uint32_t image = call_method(fx, 9, {0, sc(0x680)});
    check(offset != 0 && tint != 0 && image != 0, "find effect parameters");
    wr32(sc(0x740), 0);
    wr32(sc(0x744), 0);
    check(call_method(dev, 23, {4, 4, 1, 0, 21, 1, sc(0x740), 0}) == 0,
          "create first effect texture");
    check(call_method(dev, 23, {4, 4, 1, 0, 21, 1, sc(0x744), 0}) == 0,
          "create second effect texture");
    const uint32_t first = rd32(sc(0x740)), second = rd32(sc(0x744));
    check(first && second, "effect textures available");
    check(call_method(fx, 52, {image, first}) == 0, "set initial effect texture");
    wr32(sc(0x6c0), 0);
    const auto begin = call_method(fx, 63, {sc(0x6c0), 1});
    check(begin == 0 && rd32(sc(0x6c0)) == 1, "begin synthetic effect");
    if (!begin) {
        const auto pass = call_method(fx, 64, {0});
        check(pass == 0, "begin synthetic pass");
        if (!pass) {
            auto constant = [&](uint32_t slot, uint32_t expected, const char *name) {
                gm_zero(sc(0x700), 16);
                check(call_method(dev, slot, {0, sc(0x700), 1}) == 0 && rd32(sc(0x700)) == expected,
                      name);
            };
            constant(95, 0, "initial vertex constant");
            constant(110, 0x3f800000u, "initial pixel constant");
            check(call_method(fx, 65, {}) == 0, "unchanged commit");
            check(call_method(fx, 30, {offset, 0x3f000000u}) == 0, "change vertex parameter");
            check(call_method(fx, 65, {}) == 0, "commit vertex change");
            constant(95, 0x3f000000u, "updated vertex constant");
            constant(110, 0x3f800000u, "unchanged pixel constant");
            gm_zero(sc(0x720), 16);
            wr32(sc(0x720), 0x3e800000u);
            check(call_method(fx, 20, {tint, sc(0x720), 16}) == 0, "change pixel parameter");
            check(call_method(fx, 65, {}) == 0, "commit pixel change");
            constant(110, 0x3e800000u, "updated pixel constant");
            constant(95, 0x3f000000u, "unchanged vertex constant");
            auto bound_texture = [&]() {
                wr32(sc(0x748), 0);
                check(call_method(dev, 64, {0, sc(0x748)}) == 0, "get effect texture");
                return rd32(sc(0x748));
            };
            const uint32_t initial = bound_texture();
            check(initial != 0, "initial sampler texture bound");
            if (initial)
                call_method(initial, 2, {});
            check(call_method(fx, 52, {image, second}) == 0, "change effect texture");
            check(call_method(fx, 65, {}) == 0, "commit sampler change");
            const uint32_t updated = bound_texture();
            check(updated != 0 && updated != initial, "updated sampler texture bound");
            if (updated)
                call_method(updated, 2, {});
            check(call_method(fx, 65, {}) == 0, "unchanged sampler commit");
            const uint32_t stable = bound_texture();
            check(stable == updated, "unchanged sampler texture remains bound");
            if (stable)
                call_method(stable, 2, {});
            check(call_method(fx, 66, {}) == 0, "end synthetic pass");
        }
        check(call_method(fx, 67, {}) == 0, "end synthetic effect");
    }
    call_method(fx, 2, {});
    if (first)
        call_method(first, 2, {});
    if (second)
        call_method(second, 2, {});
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

#if defined(RECOMP_NO_VKD3D)
static unsigned include_mode = 0;
static std::vector<uint32_t> include_closes;

static void native_include_open(X86 *c) {
    check(arg(c, 0) == sc(0x900), "include this");
    check(arg(c, 1) == 0, "include local type");
    check(rd32(arg(c, 4)) == 0 && rd32(arg(c, 5)) == 0, "include outputs initialized");
    const std::string name = gm_str(arg(c, 2));
    if (name == "outer.fxh") {
        check(arg(c, 3) == 0, "root include parent");
        if (include_mode == 1) {
            wr32(arg(c, 4), sc(0xa00)); // Legitimate owned empty include.
        } else if (include_mode == 2) {
            const char *nested = "#include \"inner.fxh\"\n";
            gm_put_str(sc(0xa00), nested, 128);
            wr32(arg(c, 4), sc(0xa00));
            wr32(arg(c, 5), static_cast<uint32_t>(std::strlen(nested)));
        }
    } else {
        check(name == "inner.fxh" && arg(c, 3) == sc(0xa00), "nested include parent");
    }
    set_eax(c, 0); // Missing include deliberately returns S_OK with NULL outputs.
}

static void native_include_close(X86 *c) {
    check(arg(c, 0) == sc(0x900), "include close this");
    include_closes.push_back(arg(c, 1));
    set_eax(c, 0);
}

static void native_include_failure_fixture() {
    const auto create = tramp("d3dx9_40.dll", "D3DXCreateEffectCompiler");
    check(create != 0, "native effect compiler available");
    if (!create)
        return;
    wr32(sc(0x900), sc(0x910));
    wr32(sc(0x910), imports_alloc_trampoline("TEST", "NativeIncludeOpen", native_include_open, 6));
    wr32(sc(0x914),
         imports_alloc_trampoline("TEST", "NativeIncludeClose", native_include_close, 2));
    const char *source = "#include \"outer.fxh\"\nfloat4 color;\n";
    gm_put_str(sc(0x940), source, 128);
    for (include_mode = 0; include_mode < 3; ++include_mode) {
        include_closes.clear();
        wr32(sc(0x9c0), 0xffffffffu);
        wr32(sc(0x9c4), 0xffffffffu);
        const auto hr = call_shim(create, {sc(0x940), static_cast<uint32_t>(std::strlen(source)), 0,
                                           sc(0x900), 0, sc(0x9c0), sc(0x9c4)});
        const auto compiler = rd32(sc(0x9c0)), errors = rd32(sc(0x9c4));
        if (include_mode == 1) {
            check(hr == 0 && compiler != 0 && compiler != 0xffffffffu && !errors,
                  "owned empty include accepted");
        } else {
            check(hr == 0x80004005u && !compiler && errors != 0 && errors != 0xffffffffu,
                  "null include fails without compiler output");
            if (errors && errors != 0xffffffffu) {
                const auto message = call_method(errors, 3);
                check(message != 0, "native include diagnostic buffer");
                if (message) {
                    const std::string text = gm_str(message);
                    check(text.find(include_mode == 0 ? "outer.fxh" : "inner.fxh") !=
                                  std::string::npos &&
                              text.find("guest Open succeeded without data") != std::string::npos,
                          "native include diagnostic identifies missing span");
                }
            }
        }
        check(include_closes ==
                  (include_mode == 0 ? std::vector<uint32_t>{} : std::vector<uint32_t>{sc(0xa00)}),
              "close only owned include data");
        if (compiler && compiler != 0xffffffffu)
            call_method(compiler, 2);
        if (errors && errors != 0xffffffffu)
            call_method(errors, 2);
    }
}
#endif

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
    constexpr uint32_t null_format = d3d9_gl::null_render_target_format;
    check(call_method(factory, 10, {0, 1, 22, 1, 3, null_format}) == 0,
          "NULL render-target texture advertised");
    check(call_method(factory, 10, {0, 1, 22, 1, 1, null_format}) == 0,
          "NULL render-target surface advertised");
    for (const auto usage : {0u, 2u, 0x401u})
        check(call_method(factory, 10, {0, 1, 22, usage, 3, null_format}) == 0x8876086au,
              "NULL invalid usage rejected");
    check(call_method(factory, 10, {0, 1, 22, 1, 5, null_format}) == 0x8876086au,
          "NULL cube not advertised");
    const uint32_t dev = create_device_fixture(factory);
    check(dev != 0, "device handle non-zero");
    if (!dev)
        return 1;

    // NULL render target: descriptor-only resource, no CPU lock or sampler.
    wr32(sc(0xb00), 0);
    check(call_method(dev, 38, {0, sc(0xb00)}) == 0, "get implicit render target");
    const auto backbuffer = rd32(sc(0xb00));
    wr32(sc(0xb04), 0);
    check(call_method(dev, 23, {8, 4, 1, 1, null_format, 0, sc(0xb04), 0}) == 0,
          "create NULL render-target texture");
    const auto null_texture = rd32(sc(0xb04));
    if (backbuffer && null_texture) {
        gm_zero(sc(0xb20), 32);
        check(call_method(null_texture, 17, {0, sc(0xb20)}) == 0 &&
                  rd32(sc(0xb20)) == null_format && rd32(sc(0xb38)) == 8 && rd32(sc(0xb3c)) == 4,
              "NULL texture retains surface descriptor");
        check(call_method(null_texture, 19, {0, sc(0xb40), 0, 0}) == 0x8876086cu,
              "NULL texture cannot be locked");
        check(call_method(dev, 65, {0, null_texture}) == 0x8876086cu,
              "NULL texture cannot be sampled");
        wr32(sc(0xb08), 0);
        check(call_method(null_texture, 18, {0, sc(0xb08)}) == 0, "NULL surface view");
        const auto surface = rd32(sc(0xb08));
        if (surface) {
            check(call_method(dev, 37, {0, surface}) == 0, "bind NULL RT0");
            wr32(sc(0xb0c), 0);
            check(call_method(dev, 38, {0, sc(0xb0c)}) == 0 && rd32(sc(0xb0c)) == surface,
                  "explicit RT0 survives bridge binding");
            if (rd32(sc(0xb0c)))
                call_method(rd32(sc(0xb0c)), 2);
            gm_zero(sc(0xb50), 24);
            check(call_method(dev, 48, {sc(0xb50)}) == 0 && rd32(sc(0xb58)) == 8 &&
                      rd32(sc(0xb5c)) == 4,
                  "RT0 resets viewport to resource dimensions");
            check(call_method(dev, 37, {0, backbuffer}) == 0, "restore implicit RT0");
            call_method(surface, 2);
        }
    }
    if (null_texture)
        call_method(null_texture, 2);
    if (backbuffer)
        call_method(backbuffer, 2);
    wr32(sc(0xb10), 0xffffffffu);
    check(call_method(dev, 23, {8, 4, 2, 1, null_format, 0, sc(0xb10), 0}) == 0x8876086cu &&
              !rd32(sc(0xb10)),
          "NULL mip chain rejected without publishing an interface");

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

    test_effect_shader_dependencies(dev);

    // Scene + Clear + Present
    check(call_method(dev, 41, {}) == 0, "BeginScene");
    check(call_method(dev, 43, {0, 0, 1, 0xff102030u, 0x3f800000u, 0}) == 0, "Clear");
    check(call_method(dev, 42, {}) == 0, "EndScene");
    check(call_method(dev, 17, {0, 0, 0, 0}) == 0, "Present");

#if defined(RECOMP_NO_VKD3D)
    native_include_failure_fixture();
#endif
    {
        const auto tmp = std::filesystem::temp_directory_path() / "recomp_fxo_src_test";
        std::filesystem::remove_all(tmp);
        std::filesystem::create_directories(tmp);
        FxoSourceCapture cap(tmp.string().c_str());
        const auto saved = cap.save(0x123456789abcdef0ull, 0x10u, "technique T0 { pass P0 {} }\n");
        check(saved.has_value(), "FxoSourceCapture::save");
        const auto loaded = saved ? FxoSourceCapture::load(*saved) : std::nullopt;
        check(loaded.has_value() && loaded->flags == 0x10u &&
                  loaded->source == "technique T0 { pass P0 {} }\n",
              "FxoSourceCapture::load round-trip");
        std::filesystem::remove_all(tmp);
    }
    call_method(dev, 2, {});
    call_method(factory, 2, {});
    dx_reset();

    std::printf("d3d9_native_dx_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
