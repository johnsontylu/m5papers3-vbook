#pragma once

#include <esp_heap_caps.h>
#include <cstddef>
#include <cstdint>
#include <new>
#include <string>
#include <vector>

namespace vbook {

// Also use this allocator for nested strings: moving the vector alone would leave
// hundreds of short path/title allocations in internal SRAM on a large omnibus.
template<class T>
struct BookAllocator {
    using value_type = T;
    BookAllocator() = default;
    template<class U> BookAllocator(const BookAllocator<U>&) noexcept {}

    T* allocate(size_t n) {
        if (n > SIZE_MAX / sizeof(T)) throw std::bad_alloc();
        auto* p = heap_caps_malloc(n * sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!p) throw std::bad_alloc();
        return static_cast<T*>(p);
    }
    void deallocate(T* p, size_t) noexcept { heap_caps_free(p); }
    template<class U> bool operator==(const BookAllocator<U>&) const noexcept { return true; }
    template<class U> bool operator!=(const BookAllocator<U>&) const noexcept { return false; }
};

using BookString = std::basic_string<char, std::char_traits<char>, BookAllocator<char>>;
template<class T> using BookVector = std::vector<T, BookAllocator<T>>;

} // namespace vbook
