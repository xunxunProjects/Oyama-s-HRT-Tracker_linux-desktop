#pragma once
#include <oyama/compat/all.h>

#include <stdexcept>
#include <string>

namespace oyama { namespace storage {

/// Base class for storage-layer domain failures.  sqlstate() is the
/// five-character PostgreSQL SQLSTATE when the error came from the server,
/// and empty otherwise.  Argument checks in a few low-level helpers still
/// throw std::invalid_argument/std::runtime_error directly, so top-level
/// handlers should also catch std::exception.
class Error : public std::runtime_error {
public:
    explicit Error(std::string message, std::string sqlstate = {});

    OYAMA_NODISCARD const std::string& sqlstate() const noexcept;

private:
    std::string sqlstate_;
};

} }  // namespace oyama::storage
