#pragma once

// Runtime shader compilation needs UAM, which only the Switch build links.
#include <cstddef>

using pthread_t = int;
using pthread_attr_t = int;
inline int pthread_attr_init(pthread_attr_t *) {
    return 1;
}
inline int pthread_attr_setstacksize(pthread_attr_t *, std::size_t) {
    return 1;
}
inline int pthread_attr_destroy(pthread_attr_t *) {
    return 0;
}
inline int pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *) {
    return 1;
}
inline int pthread_join(pthread_t, void **) {
    return 0;
}
