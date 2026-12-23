#pragma once

#include "serializer.h"
#include <any>
#include <functional>
#include <memory>

namespace lct {
using ToolHandler = std::function<json(const json&)>;

namespace detail {

// The declared argument types (including references) and return type must
// survive type erasure so native calls can use the original C++ signature.
template<class F> struct callable_traits : callable_traits<decltype(&F::operator())> {};
template<class R, class... A>
struct callable_traits<R(A...)> {
    using signature = R(A...);
    using arguments = std::tuple<A...>;
};
template<class R, class... A>
struct callable_traits<R(*)(A...)> : callable_traits<R(A...)> {};
template<class R, class... A>
struct callable_traits<R(*)(A...) noexcept> : callable_traits<R(A...)> {};
template<class C, class R, class... A>
struct callable_traits<R(C::*)(A...)> : callable_traits<R(A...)> {};
template<class C, class R, class... A>
struct callable_traits<R(C::*)(A...) const> : callable_traits<R(A...)> {};
template<class C, class R, class... A>
struct callable_traits<R(C::*)(A...) noexcept> : callable_traits<R(A...)> {};
template<class C, class R, class... A>
struct callable_traits<R(C::*)(A...) const noexcept> : callable_traits<R(A...)> {};

// Each serializer chooses its input/output representations. It decodes a
// named argument according to the declared C++ type and encodes the result.
template<class Serializer>
struct SerializedBinding {
    using Input = typename Serializer::input_type;
    using Output = typename Serializer::output_type;
    using Handler = std::function<Output(const Input&)>;
    std::shared_ptr<Handler> handler;
};

// Keep the existing std::function<json(const json&)> registry ABI. A typed
// registration stores this dispatch object as the std::function's target;
// old raw/static handlers are still ordinary ToolHandlers.
struct BoundHandler {
    std::any native;      // shared_ptr<std::function<R(A...)>>
    std::any serialized;  // SerializedBinding<Serializer>
    ToolHandler json_handler;
    bool model_callable = false;

    json operator()(const json& args) const {
        if (!json_handler) {
            throw std::invalid_argument(
                "Tool uses a non-JSON serializer; use invoke_serialized or invoke_native");
        }
        return json_handler(args);
    }
};

template<class S, class A, class = void>
struct can_decode : std::false_type {};
template<class S, class A>
struct can_decode<S, A, std::void_t<decltype(std::declval<S&>().template decode<A>(
    std::declval<const typename S::input_type&>(), std::declval<const std::string&>()))>>
    : std::true_type {};

template<class S, class R, class = void>
struct can_encode : std::false_type {};
template<class S, class R>
struct can_encode<S, R, std::void_t<decltype(std::declval<S&>().encode(std::declval<R>()))>>
    : std::true_type {};

template<class S, class = void>
struct can_encode_void : std::false_type {};
template<class S>
struct can_encode_void<S, std::void_t<decltype(std::declval<S&>().encode_void())>>
    : std::true_type {};

// Decoders may produce owned values or references to real objects. Preserve
// those references in the tuple and pass arguments with the original signature.
template<class R, class... A, class S, std::size_t... I>
typename S::output_type dispatch_serialized(
    const std::shared_ptr<std::function<R(A...)>>& fn, S& codec,
    const typename S::input_type& input, const std::vector<std::string>& names,
    std::index_sequence<I...>) {
    if constexpr (!(can_decode<S, A>::value && ...)) {
        throw std::invalid_argument(
            "Tool has arguments unsupported by its serializer; use invoke_native or a custom serializer");
    } else if constexpr ((!std::is_void_v<R> && !can_encode<S, R>::value) ||
                         (std::is_void_v<R> && !can_encode_void<S>::value)) {
        throw std::invalid_argument(
            "Tool return type is unsupported by its serializer; use invoke_native or a custom serializer");
    } else {
        codec.validate(input);
        // List-initialization decodes left-to-right, before calling the user.
        std::tuple<decltype(codec.template decode<A>(input, names[I]))...> decoded{
            codec.template decode<A>(input, names[I])...
        };
        if constexpr (std::is_void_v<R>) {
            (*fn)(std::forward<A>(std::get<I>(decoded))...);
            return codec.encode_void();
        } else {
            return codec.encode((*fn)(std::forward<A>(std::get<I>(decoded))...));
        }
    }
}

template<class R, class... A, class S>
BoundHandler make_bound_handler(std::shared_ptr<std::function<R(A...)>> native,
                                std::vector<std::string> names, S&& serializer) {
    using Codec = std::decay_t<S>;
    using Binding = SerializedBinding<Codec>;
    auto codec = std::make_shared<Codec>(std::forward<S>(serializer));
    auto serialized = std::make_shared<typename Binding::Handler>(
        [native, codec, names = std::move(names)](const typename Codec::input_type& input)
            -> typename Codec::output_type {
            return dispatch_serialized(native, *codec, input, names, std::index_sequence_for<A...>{});
        });

    BoundHandler handler;
    handler.native = native;
    handler.serialized = Binding{serialized};
    if constexpr (std::is_same_v<typename Codec::input_type, json> &&
                  std::is_same_v<typename Codec::output_type, json>) {
        handler.json_handler = [serialized](const json& args) { return (*serialized)(args); };
        handler.model_callable = (can_decode<Codec, A>::value && ...) &&
            (std::is_void_v<R> ? can_encode_void<Codec>::value : can_encode<Codec, R>::value);
    }
    return handler;
}

template<class Signature, class... Actual>
decltype(auto) call_native(const ToolHandler& handler, Actual&&... args) {
    static_assert(std::is_function_v<Signature>,
                  "invoke_native requires the original C++ function signature, e.g. int(int)");
    const auto* binding = handler.target<BoundHandler>();
    if (!binding) throw std::invalid_argument("Tool was not registered with a typed binding");
    const auto* fn = std::any_cast<std::shared_ptr<std::function<Signature>>>(&binding->native);
    if (!fn) throw std::invalid_argument("Native tool signature does not match the bound function");
    return (**fn)(std::forward<Actual>(args)...);
}

template<class Serializer>
typename Serializer::output_type call_serialized(
    const ToolHandler& handler, const typename Serializer::input_type& input) {
    const auto* binding = handler.target<BoundHandler>();
    if (!binding) {
        if constexpr (std::is_same_v<Serializer, JsonSerializer>) {
            return handler(input);
        } else {
            throw std::invalid_argument("Tool has no typed serializer binding");
        }
    }
    const auto* serialized = std::any_cast<SerializedBinding<Serializer>>(&binding->serialized);
    if (!serialized) throw std::invalid_argument("Serializer does not match the tool binding");
    return (*serialized->handler)(input);
}

} // namespace detail
} // namespace lct
