#pragma once

#include "parameters.h"
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace lct {

// Serialization policy for the default JSON wire format. The function binding
// itself knows nothing about JSON argument decoding or return conversion.
struct JsonSerializer {
    using input_type = json;
    using output_type = json;

    void validate(const input_type& args) const {
        if (!args.is_object()) throw std::invalid_argument("Tool arguments must be a JSON object");
    }

    // Return an owned decoded value. SFINAE makes a non-JSON-decodable C++
    // argument legal on a native binding without instantiating json::get<T>().
    template<class Arg, class T = std::decay_t<Arg>,
             class = decltype(std::declval<const json&>().template get<T>())>
    T decode(const input_type& args, const std::string& name) const {
        if (!args.contains(name)) {
            throw std::invalid_argument("Missing required argument '" + name + "'");
        }

        try {
            const auto& value = args.at(name);
            // nlohmann::json permits numeric narrowing. Reject obvious scalar
            // integer mismatches instead of silently truncating or wrapping them.
            if constexpr (std::is_integral_v<T> && !std::is_same_v<T, bool>) {
                if (!value.is_number_integer()) {
                    throw std::invalid_argument("expected an integer");
                }
                if (value.is_number_unsigned()) {
                    if (value.get<std::uintmax_t>() >
                        static_cast<std::uintmax_t>(std::numeric_limits<T>::max())) {
                        throw std::out_of_range("integer out of range");
                    }
                } else {
                    const auto n = value.get<std::intmax_t>();
                    if constexpr (std::is_unsigned_v<T>) {
                        if (n < 0 || static_cast<std::uintmax_t>(n) >
                            static_cast<std::uintmax_t>(std::numeric_limits<T>::max())) {
                            throw std::out_of_range("integer out of range");
                        }
                    } else if (n < std::numeric_limits<T>::lowest() ||
                               n > std::numeric_limits<T>::max()) {
                        throw std::out_of_range("integer out of range");
                    }
                }
            } else if constexpr (std::is_floating_point_v<T>) {
                if (!value.is_number()) throw std::invalid_argument("expected a number");
            }
            return value.template get<T>();
        } catch (const std::exception& e) {
            throw std::invalid_argument("Invalid argument '" + name + "': " + e.what());
        }
    }

    template<class T, std::enable_if_t<std::is_constructible_v<json, T&&>, int> = 0>
    output_type encode(T&& result) const {
        return json(std::forward<T>(result));
    }

    output_type encode_void() const { return nullptr; }
};

} // namespace lct
