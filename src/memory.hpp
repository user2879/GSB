#pragma once

#include <cstddef>
#include <sys/resource.h>

namespace gsb {

// Peak resident set size of this process in bytes (Linux reports ru_maxrss
// in kilobytes).
inline std::size_t peak_rss_bytes() {
    struct rusage ru {};
    getrusage(RUSAGE_SELF, &ru);
    return static_cast<std::size_t>(ru.ru_maxrss) * 1024ULL;
}

}  // namespace gsb
