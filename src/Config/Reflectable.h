#pragma once

#include <type_traits>

namespace terra_reshape {

template <typename T>
struct is_reflectable : std::false_type {};

} // namespace terra_reshape
