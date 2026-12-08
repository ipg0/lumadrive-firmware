#pragma once

#include <cstdlib>
#include <memory>
#include <new>
#include <utility>
#include <limits>

namespace matrix {
#ifdef MATRIX_TEST_ALLOC_FAILURES
inline bool (*test_reject_allocation)(size_t) = nullptr;
#endif
template <typename object_type> struct heap_object_deleter {
  void operator()(object_type* object) const {
    if (!object)
      return;
    object->~object_type();
    std::free(object);
  }
};

template <typename object_type>
using heap_object = std::unique_ptr<object_type, heap_object_deleter<object_type>>;

// ESP-IDF's exception-disabled libstdc++ can abort inside nothrow new before
// returning nullptr. Check malloc directly for our large staging objects.
// This checks object storage; allocations inside constructors remain separate.
template <typename object_type, typename... arguments>
heap_object<object_type> make_heap_object(arguments&&... args) {
#ifdef MATRIX_TEST_ALLOC_FAILURES
  if (test_reject_allocation && test_reject_allocation(sizeof(object_type)))
    return {};
#endif
  void* storage = std::malloc(sizeof(object_type));
  if (!storage)
    return {};
  return heap_object<object_type>(new (storage) object_type(std::forward<arguments>(args)...));
}

template <typename object_type> struct heap_array_deleter {
  size_t count = 0;
  void operator()(object_type* objects) const {
    for (size_t i = 0; i < count; ++i)
      objects[i].~object_type();
    std::free(objects);
  }
};
template <typename object_type>
using heap_array = std::unique_ptr<object_type[], heap_array_deleter<object_type>>;

template <typename object_type> heap_array<object_type> make_heap_array(size_t count) {
  if (!count || count > std::numeric_limits<size_t>::max() / sizeof(object_type))
    return {};
  const auto bytes = count * sizeof(object_type);
#ifdef MATRIX_TEST_ALLOC_FAILURES
  if (test_reject_allocation && test_reject_allocation(bytes))
    return {};
#endif
  auto* objects = static_cast<object_type*>(std::malloc(bytes));
  if (!objects)
    return {};
  for (size_t i = 0; i < count; ++i)
    new (objects + i) object_type{};
  return heap_array<object_type>(objects, heap_array_deleter<object_type>{count});
}
} // namespace matrix
