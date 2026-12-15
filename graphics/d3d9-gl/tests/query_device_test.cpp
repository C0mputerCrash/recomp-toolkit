#include "../query_device.h"

#include <cstdlib>
#include <cstdint>
#include <utility>

namespace {

using namespace d3d9_gl;

void check(bool value) {
    if (!value)
        std::abort();
}

struct FakeGl {
    static inline bool current = true;
    static inline uint32_t next_query = 40;
    static inline uint32_t error = 0;
    static inline uint32_t wait_result = 0x911b;
    static inline int32_t available = 0;
    static inline uint64_t query_result = 0;
    static inline uint32_t active_query = 0;
    static inline uint32_t begin_count = 0;
    static inline uint32_t end_count = 0;
    static inline uint32_t delete_query_count = 0;
    static inline uint32_t delete_sync_count = 0;
    static inline uint32_t flush_count = 0;

    static void gen_queries(int32_t count, uint32_t *ids) {
        for (int32_t i = 0; i < count; ++i)
            ids[i] = next_query++;
    }
    static void delete_queries(int32_t count, const uint32_t *) {
        delete_query_count += uint32_t(count);
    }
    static void begin_query(uint32_t, uint32_t id) {
        active_query = id;
        ++begin_count;
    }
    static void end_query(uint32_t) {
        active_query = 0;
        ++end_count;
    }
    static void get_query_object_iv(uint32_t, uint32_t, int32_t *value) {
        *value = available;
    }
    static void get_query_object_ui64v(uint32_t, uint32_t, uint64_t *value) {
        *value = query_result;
    }
    static void *fence_sync(uint32_t condition, uint32_t) {
        check(condition == 0x9117);
        return reinterpret_cast<void *>(uintptr_t(0x100));
    }
    static uint32_t client_wait_sync(void *sync, uint32_t, uint64_t timeout) {
        check(sync == reinterpret_cast<void *>(uintptr_t(0x100)) && timeout == 0);
        return wait_result;
    }
    static void delete_sync(void *sync) {
        check(sync == reinterpret_cast<void *>(uintptr_t(0x100)));
        ++delete_sync_count;
    }
    static void flush() {
        ++flush_count;
    }
    static uint32_t get_error() {
        return std::exchange(error, 0);
    }
    static bool is_current(void *) {
        return current;
    }

    static QueryApi api() {
        QueryApi value;
        value.gen_queries = gen_queries;
        value.delete_queries = delete_queries;
        value.begin_query = begin_query;
        value.end_query = end_query;
        value.get_query_object_iv = get_query_object_iv;
        value.get_query_object_ui64v = get_query_object_ui64v;
        value.fence_sync = fence_sync;
        value.client_wait_sync = client_wait_sync;
        value.delete_sync = delete_sync;
        value.flush = flush;
        value.get_error = get_error;
        return value;
    }
};

void check_status(QueryDeviceStatus actual, QueryDeviceStatus expected) {
    check(actual == expected);
}

void query_device_regression() {
    GlQueryDevice device(FakeGl::api(), FakeGl::is_current, nullptr);
    check_status(device.initialize().status, QueryDeviceStatus::ok);
    check_status(device.create(7).status, QueryDeviceStatus::unsupported_type);

    const auto event = device.create(d3d9_query_event);
    check_status(event.status, QueryDeviceStatus::ok);
    check(event.value != 0);
    check(device.type(event.value).value == d3d9_query_event);
    auto poll = device.get_data(event.value, false);
    check_status(poll.status, QueryDeviceStatus::ok);
    check(poll.ready && poll.value == 1);
    check_status(device.issue(event.value, 2).status, QueryDeviceStatus::invalid_state);
    check_status(device.issue(event.value, 1).status, QueryDeviceStatus::ok);
    FakeGl::wait_result = 0x911b;
    poll = device.get_data(event.value, false);
    check_status(poll.status, QueryDeviceStatus::ok);
    check(!poll.ready && FakeGl::flush_count == 0);
    FakeGl::wait_result = 0x911c;
    poll = device.get_data(event.value, true);
    check_status(poll.status, QueryDeviceStatus::ok);
    check(poll.ready && poll.value == 1 && FakeGl::flush_count == 1);
    check(FakeGl::delete_sync_count == 1);

    const auto occlusion = device.create(d3d9_query_occlusion);
    const auto nested = device.create(d3d9_query_occlusion);
    check_status(occlusion.status, QueryDeviceStatus::ok);
    check_status(nested.status, QueryDeviceStatus::ok);
    poll = device.get_data(occlusion.value, false);
    check(poll.ready && poll.value == 0);
    check_status(device.issue(occlusion.value, 2).status, QueryDeviceStatus::ok);
    check_status(device.issue(nested.value, 2).status, QueryDeviceStatus::invalid_state);
    poll = device.get_data(occlusion.value, false);
    check(!poll.ready);
    check_status(device.issue(nested.value, 1).status, QueryDeviceStatus::invalid_state);
    check_status(device.issue(occlusion.value, 1).status, QueryDeviceStatus::ok);
    FakeGl::available = 0;
    poll = device.get_data(occlusion.value, true);
    check(!poll.ready && FakeGl::flush_count == 2);
    FakeGl::available = 1;
    FakeGl::query_result = 1234;
    poll = device.get_data(occlusion.value, false);
    check_status(poll.status, QueryDeviceStatus::ok);
    check(poll.ready && poll.value == 1234);
    poll = device.get_data(occlusion.value, false);
    check(poll.ready && poll.value == 1234);

    check_status(device.issue(occlusion.value, 2).status, QueryDeviceStatus::ok);
    check_status(device.issue(occlusion.value, 1).status, QueryDeviceStatus::ok);
    FakeGl::query_result = uint64_t(UINT32_MAX) + 99;
    poll = device.get_data(occlusion.value, false);
    check(poll.ready && poll.value == UINT32_MAX);

    FakeGl::current = false;
    check_status(device.type(occlusion.value).status, QueryDeviceStatus::wrong_context);
    FakeGl::current = true;
    check_status(device.destroy(event.value).status, QueryDeviceStatus::ok);
    check_status(device.destroy(occlusion.value).status, QueryDeviceStatus::ok);
    check_status(device.destroy(nested.value).status, QueryDeviceStatus::ok);
    check(FakeGl::delete_query_count == 2);
    check_status(device.destroy(nested.value).status, QueryDeviceStatus::invalid_handle);
    check_status(device.shutdown().status, QueryDeviceStatus::ok);
    check(FakeGl::begin_count == 2 && FakeGl::end_count == 2);
}

} // namespace

int main() {
    query_device_regression();
}
