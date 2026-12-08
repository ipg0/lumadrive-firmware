#pragma once

#include "animation_interpolation.hpp"
#include <new>

template <>
class animation_effect_instance<animation_effect_type::STATIC_COLOR>
    : public timed_animation_effect_instance {
public:
  animation_effect_instance(alpha_color color, uint32_t duration_ms)
      : timed_animation_effect_instance(duration_ms), _color(color) {}

  animation_effect_type type() const override { return animation_effect_type::STATIC_COLOR; }

  esp_err_t render(render_target& driver) const override { return driver.fill(_color); }

private:
  alpha_color _color;
};

template <>
class animation_effect_descriptor<animation_effect_type::STATIC_COLOR>
    : public animation_effect_descriptor_base {
public:
  // A zero duration holds the color until the entry is stopped or removed.
  explicit animation_effect_descriptor(alpha_color color, uint32_t duration_ms = 0)
      : _color(color), _duration_ms(duration_ms) {}

  animation_effect_type type() const override { return animation_effect_type::STATIC_COLOR; }

  animation_effect_instance_base* create_instance() const override {
    return new (std::nothrow)
        animation_effect_instance<animation_effect_type::STATIC_COLOR>(_color, _duration_ms);
  }

private:
  alpha_color _color;
  uint32_t _duration_ms;
};
