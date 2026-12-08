#pragma once

#include "heap_object.hpp"
#include <algorithm>
#include <type_traits>
#include <utility>

namespace matrix {
// Empty queues allocate nothing. Growth is checked explicitly because the
// firmware is built without exceptions and standard containers can abort on OOM.
template <typename value_type, size_t limit> class bounded_queue {
  static_assert(limit > 0 && std::is_trivially_copyable_v<value_type>);

public:
  bounded_queue() = default;
  bounded_queue(bounded_queue&& other) noexcept { *this = std::move(other); }
  bounded_queue& operator=(bounded_queue&& other) noexcept {
    if (this != &other) {
      _values = std::move(other._values);
      _size = std::exchange(other._size, 0);
      _capacity = std::exchange(other._capacity, 0);
    }
    return *this;
  }
  bool empty() const { return !_size; }
  size_t size() const { return _size; }
  value_type& front() { return _values[0]; }
  const value_type& front() const { return _values[0]; }
  const value_type& back() const { return _values[_size - 1]; }
  bool push_back(const value_type& value) {
    if (_size == limit)
      return false;
    if (_size == _capacity) {
      const auto capacity = std::min(limit, _capacity ? _capacity * 2 : size_t{4});
      auto values = make_heap_array<value_type>(capacity);
      if (!values)
        return false;
      if (_size)
        std::copy_n(_values.get(), _size, values.get());
      _values = std::move(values);
      _capacity = capacity;
    }
    _values[_size++] = value;
    return true;
  }
  void pop_front() {
    if (_size) {
      std::move(_values.get() + 1, _values.get() + _size, _values.get());
      --_size;
    }
  }
  void clear() {
    _values.reset();
    _size = _capacity = 0;
  }

private:
  heap_array<value_type> _values;
  size_t _size = 0, _capacity = 0;
};
} // namespace matrix
