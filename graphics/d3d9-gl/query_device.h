#pragma once

#include <cstdint>
#include <map>
#include <string>

#if defined(_WIN32)
#define D3D9_GL_QUERY_APIENTRY __stdcall
#else
#define D3D9_GL_QUERY_APIENTRY
#endif

namespace d3d9_gl {

constexpr uint32_t d3d9_query_event = 8;
constexpr uint32_t d3d9_query_occlusion = 9;

enum class QueryDeviceStatus : uint8_t {
    ok,
    invalid_argument,
    invalid_handle,
    invalid_state,
    unsupported_type,
    out_of_memory,
    missing_api,
    wrong_context,
    driver_error,
};

struct QueryDeviceResult {
    QueryDeviceStatus status = QueryDeviceStatus::ok;
    uint32_t value = 0;
    uint32_t gl_error = 0;
};

struct QueryPollResult {
    QueryDeviceStatus status = QueryDeviceStatus::ok;
    bool ready = false;
    uint32_t value = 0;
    uint32_t gl_error = 0;
};

struct QueryApi {
    void(D3D9_GL_QUERY_APIENTRY *gen_queries)(int32_t, uint32_t *) = nullptr;
    void(D3D9_GL_QUERY_APIENTRY *delete_queries)(int32_t, const uint32_t *) = nullptr;
    void(D3D9_GL_QUERY_APIENTRY *begin_query)(uint32_t, uint32_t) = nullptr;
    void(D3D9_GL_QUERY_APIENTRY *end_query)(uint32_t) = nullptr;
    void(D3D9_GL_QUERY_APIENTRY *get_query_object_iv)(uint32_t, uint32_t, int32_t *) = nullptr;
    void(D3D9_GL_QUERY_APIENTRY *get_query_object_ui64v)(uint32_t, uint32_t, uint64_t *) = nullptr;
    void *(D3D9_GL_QUERY_APIENTRY *fence_sync)(uint32_t, uint32_t) = nullptr;
    uint32_t(D3D9_GL_QUERY_APIENTRY *client_wait_sync)(void *, uint32_t, uint64_t) = nullptr;
    void(D3D9_GL_QUERY_APIENTRY *delete_sync)(void *) = nullptr;
    void(D3D9_GL_QUERY_APIENTRY *flush)() = nullptr;
    uint32_t(D3D9_GL_QUERY_APIENTRY *get_error)() = nullptr;
};

template <class Resolve>
bool load_query_api(Resolve resolve, void *context, QueryApi &out, std::string &error) {
    QueryApi api;
#define D3D9_GL_LOAD_QUERY(member, name)                                                           \
    api.member = reinterpret_cast<decltype(api.member)>(resolve(context, name));                   \
    if (!api.member) {                                                                             \
        error = std::string("missing OpenGL query entry point ") + name;                           \
        return false;                                                                              \
    }
    D3D9_GL_LOAD_QUERY(gen_queries, "glGenQueries")
    D3D9_GL_LOAD_QUERY(delete_queries, "glDeleteQueries")
    D3D9_GL_LOAD_QUERY(begin_query, "glBeginQuery")
    D3D9_GL_LOAD_QUERY(end_query, "glEndQuery")
    D3D9_GL_LOAD_QUERY(get_query_object_iv, "glGetQueryObjectiv")
    D3D9_GL_LOAD_QUERY(get_query_object_ui64v, "glGetQueryObjectui64v")
    D3D9_GL_LOAD_QUERY(fence_sync, "glFenceSync")
    D3D9_GL_LOAD_QUERY(client_wait_sync, "glClientWaitSync")
    D3D9_GL_LOAD_QUERY(delete_sync, "glDeleteSync")
    D3D9_GL_LOAD_QUERY(flush, "glFlush")
    D3D9_GL_LOAD_QUERY(get_error, "glGetError")
#undef D3D9_GL_LOAD_QUERY
    out = api;
    return true;
}

class GlQueryDevice {
  public:
    using IsCurrent = bool (*)(void *);

    GlQueryDevice(QueryApi api, IsCurrent is_current, void *context)
        : api_(api), is_current_(is_current), context_(context) {}

    QueryDeviceResult initialize() {
        if (!is_current_ || !is_current_(context_))
            return {QueryDeviceStatus::wrong_context};
        if (!api_.gen_queries || !api_.delete_queries || !api_.begin_query || !api_.end_query ||
            !api_.get_query_object_iv || !api_.get_query_object_ui64v || !api_.fence_sync ||
            !api_.client_wait_sync || !api_.delete_sync || !api_.flush || !api_.get_error)
            return {QueryDeviceStatus::missing_api};
        initialized_ = true;
        return {};
    }

    QueryDeviceResult create(uint32_t type) {
        if (const auto status = ready(); status != QueryDeviceStatus::ok)
            return {status};
        if (type != d3d9_query_event && type != d3d9_query_occlusion)
            return {QueryDeviceStatus::unsupported_type};
        uint32_t gl_query = 0;
        if (type == d3d9_query_occlusion) {
            api_.gen_queries(1, &gl_query);
            const uint32_t error = api_.get_error();
            if (error || !gl_query) {
                if (gl_query)
                    api_.delete_queries(1, &gl_query);
                return {QueryDeviceStatus::driver_error, 0, error};
            }
        }
        const uint32_t handle = next_handle();
        if (!handle) {
            if (gl_query)
                api_.delete_queries(1, &gl_query);
            return {QueryDeviceStatus::out_of_memory};
        }
        try {
            records_.emplace(handle, Record{type, gl_query});
        } catch (...) {
            if (gl_query)
                api_.delete_queries(1, &gl_query);
            return {QueryDeviceStatus::out_of_memory};
        }
        return {QueryDeviceStatus::ok, handle};
    }

    QueryDeviceResult destroy(uint32_t handle) {
        if (const auto status = ready(); status != QueryDeviceStatus::ok)
            return {status};
        auto it = records_.find(handle);
        if (it == records_.end())
            return {QueryDeviceStatus::invalid_handle};
        uint32_t gl_error = 0;
        if (active_occlusion_ == handle) {
            api_.end_query(gl_samples_passed);
            gl_error = api_.get_error();
            active_occlusion_ = 0;
        }
        if (it->second.sync) {
            api_.delete_sync(it->second.sync);
            it->second.sync = nullptr;
            gl_error |= api_.get_error();
        }
        if (it->second.gl_query) {
            api_.delete_queries(1, &it->second.gl_query);
            gl_error |= api_.get_error();
        }
        records_.erase(it);
        return gl_error ? QueryDeviceResult{QueryDeviceStatus::driver_error, 0, gl_error}
                        : QueryDeviceResult{};
    }

    QueryDeviceResult type(uint32_t handle) const {
        if (const auto status = ready(); status != QueryDeviceStatus::ok)
            return {status};
        const auto it = records_.find(handle);
        if (it == records_.end())
            return {QueryDeviceStatus::invalid_handle};
        return {QueryDeviceStatus::ok, it->second.type};
    }

    QueryDeviceResult issue(uint32_t handle, uint32_t flags) {
        if (const auto status = ready(); status != QueryDeviceStatus::ok)
            return {status};
        auto it = records_.find(handle);
        if (it == records_.end())
            return {QueryDeviceStatus::invalid_handle};
        if (flags != d3dissue_end && flags != d3dissue_begin)
            return {QueryDeviceStatus::invalid_argument};
        Record &record = it->second;
        if (record.type == d3d9_query_event) {
            if (flags != d3dissue_end)
                return {QueryDeviceStatus::invalid_state};
            void *sync = api_.fence_sync(gl_sync_gpu_commands_complete, 0);
            const uint32_t error = api_.get_error();
            if (error || !sync)
                return {QueryDeviceStatus::driver_error, 0, error};
            if (record.sync)
                api_.delete_sync(record.sync);
            record.sync = sync;
            record.state = State::pending;
            record.value = 0;
            return {};
        }
        if (record.type != d3d9_query_occlusion)
            return {QueryDeviceStatus::unsupported_type};
        if (flags == d3dissue_begin) {
            if (active_occlusion_ || record.state == State::recording)
                return {QueryDeviceStatus::invalid_state};
            api_.begin_query(gl_samples_passed, record.gl_query);
            const uint32_t error = api_.get_error();
            if (error)
                return {QueryDeviceStatus::driver_error, 0, error};
            active_occlusion_ = handle;
            record.state = State::recording;
            record.value = 0;
            return {};
        }
        if (active_occlusion_ != handle || record.state != State::recording)
            return {QueryDeviceStatus::invalid_state};
        api_.end_query(gl_samples_passed);
        const uint32_t error = api_.get_error();
        if (error)
            return {QueryDeviceStatus::driver_error, 0, error};
        active_occlusion_ = 0;
        record.state = State::pending;
        return {};
    }

    QueryPollResult get_data(uint32_t handle, bool flush) {
        if (const auto status = ready(); status != QueryDeviceStatus::ok)
            return {status};
        auto it = records_.find(handle);
        if (it == records_.end())
            return {QueryDeviceStatus::invalid_handle};
        Record &record = it->second;
        if (record.type == d3d9_query_event) {
            if (record.state == State::idle || record.state == State::done)
                return {QueryDeviceStatus::ok, true, 1};
            if (flush)
                api_.flush();
            const uint32_t wait = api_.client_wait_sync(record.sync, 0, 0);
            const uint32_t error = api_.get_error();
            if (error || wait == gl_wait_failed)
                return {QueryDeviceStatus::driver_error, false, 0, error};
            if (wait == gl_already_signaled || wait == gl_condition_satisfied) {
                api_.delete_sync(record.sync);
                record.sync = nullptr;
                record.state = State::done;
                record.value = 1;
                const uint32_t delete_error = api_.get_error();
                if (delete_error)
                    return {QueryDeviceStatus::driver_error, false, 0, delete_error};
                return {QueryDeviceStatus::ok, true, 1};
            }
            if (wait == gl_timeout_expired)
                return {QueryDeviceStatus::ok, false, 0};
            return {QueryDeviceStatus::driver_error, false, 0, error};
        }
        if (record.type != d3d9_query_occlusion)
            return {QueryDeviceStatus::unsupported_type};
        if (record.state == State::idle)
            return {QueryDeviceStatus::ok, true, 0};
        if (record.state == State::recording)
            return {QueryDeviceStatus::ok, false, 0};
        if (record.state == State::done)
            return {QueryDeviceStatus::ok, true, record.value};
        if (flush)
            api_.flush();
        int32_t available = 0;
        api_.get_query_object_iv(record.gl_query, gl_query_result_available, &available);
        uint32_t error = api_.get_error();
        if (error)
            return {QueryDeviceStatus::driver_error, false, 0, error};
        if (!available)
            return {QueryDeviceStatus::ok, false, 0};
        uint64_t value = 0;
        api_.get_query_object_ui64v(record.gl_query, gl_query_result, &value);
        error = api_.get_error();
        if (error)
            return {QueryDeviceStatus::driver_error, false, 0, error};
        record.value = value > UINT32_MAX ? UINT32_MAX : uint32_t(value);
        record.state = State::done;
        return {QueryDeviceStatus::ok, true, record.value};
    }

    QueryDeviceResult shutdown() {
        if (!initialized_)
            return {};
        if (!is_current_ || !is_current_(context_))
            return {QueryDeviceStatus::wrong_context};
        uint32_t gl_error = 0;
        if (active_occlusion_) {
            api_.end_query(gl_samples_passed);
            gl_error = api_.get_error();
            active_occlusion_ = 0;
        }
        for (auto &entry : records_) {
            auto &record = entry.second;
            if (record.sync) {
                api_.delete_sync(record.sync);
                record.sync = nullptr;
                gl_error |= api_.get_error();
            }
            if (record.gl_query) {
                api_.delete_queries(1, &record.gl_query);
                gl_error |= api_.get_error();
            }
        }
        records_.clear();
        initialized_ = false;
        return gl_error ? QueryDeviceResult{QueryDeviceStatus::driver_error, 0, gl_error}
                        : QueryDeviceResult{};
    }

    void abandon_context() {
        records_.clear();
        active_occlusion_ = 0;
        initialized_ = false;
    }

  private:
    enum class State : uint8_t { idle, recording, pending, done };
    struct Record {
        uint32_t type = 0;
        uint32_t gl_query = 0;
        void *sync = nullptr;
        State state = State::idle;
        uint32_t value = 0;
    };

    static constexpr uint32_t gl_samples_passed = 0x8914;
    static constexpr uint32_t gl_query_result = 0x8866;
    static constexpr uint32_t gl_query_result_available = 0x8867;
    static constexpr uint32_t gl_sync_gpu_commands_complete = 0x9117;
    static constexpr uint32_t gl_already_signaled = 0x911a;
    static constexpr uint32_t gl_timeout_expired = 0x911b;
    static constexpr uint32_t gl_condition_satisfied = 0x911c;
    static constexpr uint32_t gl_wait_failed = 0x911d;
    static constexpr uint32_t d3dissue_end = 1;
    static constexpr uint32_t d3dissue_begin = 2;

    QueryDeviceStatus ready() const {
        if (!initialized_)
            return QueryDeviceStatus::missing_api;
        return is_current_ && is_current_(context_) ? QueryDeviceStatus::ok
                                                    : QueryDeviceStatus::wrong_context;
    }

    uint32_t next_handle() {
        if (records_.size() >= UINT32_MAX - uint64_t(1))
            return 0;
        for (size_t attempts = 0; attempts <= records_.size(); ++attempts) {
            const uint32_t handle = next_handle_++;
            if (handle && records_.find(handle) == records_.end())
                return handle;
        }
        return 0;
    }

    QueryApi api_;
    IsCurrent is_current_ = nullptr;
    void *context_ = nullptr;
    std::map<uint32_t, Record> records_;
    uint32_t next_handle_ = 1;
    uint32_t active_occlusion_ = 0;
    bool initialized_ = false;
};

} // namespace d3d9_gl

#undef D3D9_GL_QUERY_APIENTRY
