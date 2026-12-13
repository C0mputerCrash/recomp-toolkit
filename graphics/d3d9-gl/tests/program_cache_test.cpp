#include "../gl_program_cache.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstring>
#include <string>

namespace {

struct FakeGl {
    uint32_t next_handle = 1;
    uint32_t shader_creates = 0;
    uint32_t program_creates = 0;
    uint32_t shader_deletes = 0;
    uint32_t program_deletes = 0;
    bool compile_ok = true;
    bool link_ok = true;
};

FakeGl fake;

uint32_t create_shader(uint32_t) {
    ++fake.shader_creates;
    return fake.next_handle++;
}
void shader_source(uint32_t, int32_t, const char *const *, const int32_t *) {}
void compile_shader(uint32_t) {}
void get_shader_iv(uint32_t, uint32_t pname, int32_t *value) {
    *value = pname == 0x8B81 ? fake.compile_ok : (pname == 0x8B84 ? 64 : 1);
}
void get_shader_info_log(uint32_t, int32_t, int32_t *length, char *log) {
    constexpr char message[] = "test shader compile error";
    std::memcpy(log, message, sizeof(message));
    *length = sizeof(message) - 1;
}
void delete_shader(uint32_t) {
    ++fake.shader_deletes;
}
uint32_t create_program() {
    ++fake.program_creates;
    return fake.next_handle++;
}
void attach_shader(uint32_t, uint32_t) {}
void link_program(uint32_t) {}
void get_program_iv(uint32_t, uint32_t pname, int32_t *value) {
    *value = pname == 0x8B82 ? fake.link_ok : (pname == 0x8B84 ? 64 : 1);
}
void get_program_info_log(uint32_t, int32_t, int32_t *length, char *log) {
    constexpr char message[] = "test program link error";
    std::memcpy(log, message, sizeof(message));
    *length = sizeof(message) - 1;
}
void delete_program(uint32_t) {
    ++fake.program_deletes;
}

d3d9_gl::ProgramApi api() {
    return {create_shader,       shader_source,  compile_shader,       get_shader_iv,
            get_shader_info_log, delete_shader,  create_program,       attach_shader,
            link_program,        get_program_iv, get_program_info_log, delete_program};
}

void cache_hit_reuses_the_linked_program() {
    fake = {};
    d3d9_gl::ProgramCache cache(api());
    const auto first = cache.get_or_create("vertex", "fragment");
    const auto second = cache.get_or_create("vertex", "fragment");
    assert(first && !first.cache_hit);
    assert(second && second.cache_hit && second.program == first.program);
    assert(fake.shader_creates == 2 && fake.program_creates == 1);
    assert(cache.size() == 1);
    cache.clear();
    assert(fake.program_deletes == 1 && cache.size() == 0);
}

void cache_evicts_least_recently_used_programs() {
    fake = {};
    d3d9_gl::ProgramCache cache(api(), 2);
    const auto first = cache.get_or_create("v1", "p1");
    cache.get_or_create("v2", "p2");
    assert(cache.get_or_create("v1", "p1").cache_hit);
    cache.get_or_create("v3", "p3");
    assert(fake.program_deletes == 1 && cache.size() == 2);
    assert(cache.get_or_create("v1", "p1").cache_hit);
    assert(!cache.get_or_create("v2", "p2").cache_hit);
    assert(first.program != 0);
}

void shader_and_link_failures_are_reported_without_caching() {
    fake = {};
    d3d9_gl::ProgramCache cache(api());
    fake.compile_ok = false;
    const auto shader_failure = cache.get_or_create("vertex", "fragment");
    assert(!shader_failure &&
           shader_failure.error.find("test shader compile error") != std::string::npos);
    assert(cache.size() == 0 && fake.shader_deletes == 1);

    fake.compile_ok = true;
    fake.link_ok = false;
    const auto link_failure = cache.get_or_create("vertex", "fragment");
    assert(!link_failure &&
           link_failure.error.find("test program link error") != std::string::npos);
    assert(cache.size() == 0 && fake.shader_deletes == 3 && fake.program_deletes == 1);
}

void empty_sources_are_rejected_before_gl_calls() {
    fake = {};
    d3d9_gl::ProgramCache cache(api());
    const auto result = cache.get_or_create("", "fragment");
    assert(!result && result.error.find("both GLSL shader stages") != std::string::npos);
    assert(fake.shader_creates == 0 && fake.program_creates == 0);
}

void missing_program_proc_is_reported() {
    d3d9_gl::ProgramApi loaded{};
    std::string error;
    assert(!d3d9_gl::load_program_api(nullptr, nullptr, loaded, error));
    assert(error.find("resolver is null") != std::string::npos);
    assert(!loaded.create_shader);
}

} // namespace

int main() {
    cache_hit_reuses_the_linked_program();
    cache_evicts_least_recently_used_programs();
    shader_and_link_failures_are_reported_without_caching();
    empty_sources_are_rejected_before_gl_calls();
    missing_program_proc_is_reported();
}
