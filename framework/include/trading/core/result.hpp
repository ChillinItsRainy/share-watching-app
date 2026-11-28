// SPDX-License-Identifier: Apache-2.0
// NTF core: Result<T>, Error and ErrorCode (NTF spec §4.1).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace trading {

// Explicit values: frozen and equal to the NTF_ERROR_* constants of the C ABI.
enum class ErrorCode : std::int32_t {
    InvalidArgument = 1,
    InvalidConfiguration = 2,
    InvalidTimeframe = 3,
    InvalidSymbol = 4,
    InsufficientHistory = 5,
    HistoryCapacity = 6,
    MissingValue = 7,
    DataUnavailable = 8,
    ProviderFailure = 9,
    UnsupportedFeature = 10,
    ResourceLimit = 11,
    RuntimeFailure = 12,
    OrderRejected = 13,
    AbiMismatch = 14,
    InternalError = 15
};

enum class Severity : std::uint8_t { Info, Warning, Error, Critical };
enum class LogLevel : std::uint8_t { Trace, Debug, Info, Warning, Error, Critical };

std::string_view to_string(ErrorCode code) noexcept;
ErrorCode error_code_from_int(std::int32_t value) noexcept;

struct Error {
    ErrorCode code{ErrorCode::InternalError};
    std::string message;
    std::string component;
    std::string context;
    Severity severity{Severity::Error};
    std::vector<std::pair<std::string, std::string>> structured_context;
    std::string source_location;

    Error() = default;
    Error(ErrorCode c, std::string m) : code(c), message(std::move(m)) {}
    Error(ErrorCode c, std::string m, std::string comp)
        : code(c), message(std::move(m)), component(std::move(comp)) {}

    std::string describe() const;
};

template <class T>
class [[nodiscard]] Result {
    static_assert(!std::is_same_v<std::remove_cvref_t<T>, Error>, "Result<Error> is not allowed");

public:
    Result(const T& v) : v_(std::in_place_index<0>, v) {}
    Result(T&& v) : v_(std::in_place_index<0>, std::move(v)) {}
    Result(Error e) : v_(std::in_place_index<1>, std::move(e)) {}
    template <class U>
        requires(std::is_constructible_v<T, U &&> && !std::is_same_v<std::remove_cvref_t<U>, T> &&
                 !std::is_same_v<std::remove_cvref_t<U>, Error> &&
                 !std::is_same_v<std::remove_cvref_t<U>, Result>)
    Result(U&& u) : v_(std::in_place_index<0>, std::forward<U>(u)) {}

    bool ok() const noexcept { return v_.index() == 0; }
    bool has_value() const noexcept { return ok(); }
    explicit operator bool() const noexcept { return ok(); }

    T& value() & { return std::get<0>(v_); }
    const T& value() const& { return std::get<0>(v_); }
    T&& value() && { return std::get<0>(std::move(v_)); }

    const Error& error() const& { return std::get<1>(v_); }
    Error&& error() && { return std::get<1>(std::move(v_)); }

    T value_or(T fallback) const { return ok() ? std::get<0>(v_) : std::move(fallback); }

private:
    std::variant<T, Error> v_;
};

template <>
class [[nodiscard]] Result<void> {
public:
    Result() = default;
    Result(Error e) : v_(std::in_place_index<1>, std::move(e)) {}

    bool ok() const noexcept { return v_.index() == 0; }
    bool has_value() const noexcept { return ok(); }
    explicit operator bool() const noexcept { return ok(); }

    const Error& error() const& { return std::get<1>(v_); }
    Error&& error() && { return std::get<1>(std::move(v_)); }

private:
    std::variant<std::monostate, Error> v_;
};

inline Error make_error(ErrorCode code, std::string message, std::string component = {}) {
    return Error(code, std::move(message), std::move(component));
}

}  // namespace trading

#define TRADING_TRY(expr)                                   \
    do {                                                    \
        auto ntf_r_ = (expr);                               \
        if (!ntf_r_) return std::move(ntf_r_).error();      \
    } while (false)

#define TRADING_TRY_ASSIGN(name, expr)                      \
    auto name##_result_ = (expr);                           \
    if (!name##_result_) return std::move(name##_result_).error(); \
    auto name = std::move(name##_result_).value()
