#include <cstdint>
#include <string>


template<typename Handler>
constexpr void parsing_early_exit(const char * ptr, std::size_t len,Handler&& handler) noexcept {

  const char * const end_ptr = ptr + len;

  while (ptr < end_ptr) {
    //tag
    uint32_t tag = 0;
    while (ptr < end_ptr && *ptr != '=') {
      tag = tag * 10 + (*ptr - '0');
      ++ptr;
    }

    //
    if (ptr == end_ptr) break;
    ++ptr; //jumo over =

    //  value
    const char * const start_val = ptr;
    while (ptr < end_ptr && *ptr != '/0x1') {
      ++ptr;
    }

    std::size_t val_len = static_cast<std::size_t>(ptr - start_val);

    if (!handler(tag,std::string_view(start_val,val_len))) {
      break; //early exit
    }

    if (ptr < end_ptr) {
      ++ptr;
    }
    // val
  }
}