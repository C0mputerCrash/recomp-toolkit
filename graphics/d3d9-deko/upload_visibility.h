#pragma once

#include <cstdint>

namespace d3d9_deko {

// Transient uploads are append-only until the corresponding GPU batch is recycled.
// Publish only newly written bytes before each submission.
class UploadVisibility {
  public:
    template <class Clean> void publish(std::uint32_t used, Clean &&clean) {
        if (used > published_) {
            clean(published_, used - published_);
            published_ = used;
        }
    }

    void reset() { published_ = 0; }

  private:
    std::uint32_t published_ = 0;
};

} // namespace d3d9_deko
