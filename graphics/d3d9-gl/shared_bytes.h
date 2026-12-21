#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace d3d9_gl {
// Copy-on-write byte storage. Copies and published snapshots share one
// allocation. Published storage never changes, so consumers may use the pointer
// identity of a snapshot to recognize unchanged contents.
class SharedBytes {
  public:
    using Snapshot = std::shared_ptr<const std::vector<std::uint8_t>>;

    SharedBytes() = default;
    SharedBytes &operator=(std::vector<std::uint8_t> bytes) {
        storage_ = std::make_shared<std::vector<std::uint8_t>>(std::move(bytes));
        published_ = false;
        return *this;
    }
    SharedBytes &operator=(Snapshot snapshot) {
        storage_ = std::const_pointer_cast<std::vector<std::uint8_t>>(snapshot);
        published_ = true;
        return *this;
    }
    void assign(std::size_t count, std::uint8_t value) {
        *this = std::vector<std::uint8_t>(count, value);
    }
    bool empty() const {
        return !storage_ || storage_->empty();
    }
    std::size_t size() const {
        return storage_ ? storage_->size() : 0;
    }
    const std::uint8_t *data() const {
        return storage_ ? storage_->data() : nullptr;
    }
    // Detaches from every copy and snapshot before returning writable storage.
    std::uint8_t *writable() {
        if (!storage_)
            return nullptr;
        if (published_ || storage_.use_count() != 1)
            *this = std::vector<std::uint8_t>(*storage_);
        return storage_->data();
    }
    Snapshot share() const {
        published_ = true;
        return storage_;
    }

  private:
    std::shared_ptr<std::vector<std::uint8_t>> storage_;
    mutable bool published_ = false;
};
} // namespace d3d9_gl
