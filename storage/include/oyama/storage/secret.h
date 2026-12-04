#pragma once

#include <sodium.h>

#include <string>

namespace oyama { namespace storage {

/// Overwrites the string's bytes with zeroes and clears it.  Use for
/// normalized phrases, decrypted backup plaintext, and other short-lived
/// secret copies.
inline void wipe_string(std::string& value) {
    if (!value.empty()) {
        sodium_memzero(value.data(), value.size());
    }
    value.clear();
}

} }  // namespace oyama::storage
