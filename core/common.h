// Shared status/result types and small utilities used by every core module.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace jocasta {

enum class Error : int {
    ok = 0,
    invalid_argument = 1,
    not_found = 2,
    already_exists = 3,
    io = 4,
    database = 5,
    unsupported = 6,
    limit_exceeded = 7,
    cancelled = 8,
    conflict = 9,
    internal = 10,
};

inline std::string_view error_name(Error e) {
    switch (e) {
        case Error::ok: return "ok";
        case Error::invalid_argument: return "invalid_argument";
        case Error::not_found: return "not_found";
        case Error::already_exists: return "already_exists";
        case Error::io: return "io";
        case Error::database: return "database";
        case Error::unsupported: return "unsupported";
        case Error::limit_exceeded: return "limit_exceeded";
        case Error::cancelled: return "cancelled";
        case Error::conflict: return "conflict";
        case Error::internal: return "internal";
    }
    return "internal";
}

struct Status {
    Error code = Error::ok;
    std::string message;

    Status() = default;
    Status(Error c, std::string m) : code(c), message(std::move(m)) {}

    bool ok() const { return code == Error::ok; }
    explicit operator bool() const { return ok(); }

    static Status success() { return {}; }
    static Status error(Error c, std::string m) { return Status(c, std::move(m)); }
};

template <typename T>
class Result {
public:
    Result(T value) : value_(std::move(value)) {}
    Result(Status status) : status_(std::move(status)) {}

    bool ok() const { return status_.ok(); }
    explicit operator bool() const { return ok(); }
    const Status& status() const { return status_; }

    T& value() { return *value_; }
    const T& value() const { return *value_; }
    T value_or(T fallback) const { return value_ ? *value_ : std::move(fallback); }
    T& operator*() { return *value_; }
    const T& operator*() const { return *value_; }
    T* operator->() { return &*value_; }
    const T* operator->() const { return &*value_; }

private:
    Status status_;
    std::optional<T> value_;
};

template <>
class Result<void> {
public:
    Result() = default;
    Result(Status status) : status_(std::move(status)) {}
    bool ok() const { return status_.ok(); }
    explicit operator bool() const { return ok(); }
    const Status& status() const { return status_; }

private:
    Status status_;
};

// ISO-8601 UTC timestamp, second precision ("2026-11-30T12:00:00Z").
std::string now_iso8601();

// Lowercase an ASCII string in place, useful for extensions and MIME types.
std::string ascii_lower(std::string_view text);

// True when `text` starts with `prefix` (ASCII, case sensitive).
bool starts_with(std::string_view text, std::string_view prefix);

std::string trim(std::string_view text);

}  // namespace jocasta
