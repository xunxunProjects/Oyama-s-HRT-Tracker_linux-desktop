#pragma once
#include <oyama/compat/all.h>

#include <cstddef>

namespace oyama { namespace storage {

/// Maximum JSON nesting depth accepted before nlohmann's recursive parser sees
/// the text.  Backup files and single vault records share the limit.
constexpr std::size_t kMaxJsonDepth = 64;

/// Maximum size of one JSON record (extras, PK params, or a CLI `@FILE`) in
/// bytes.  Backup files have their own larger file-level cap.
constexpr std::size_t kMaxRecordJsonBytes = 1U * 1024U * 1024U;

/// Iterative, string/escape-aware scan.  It does not validate JSON; it only
/// bounds nesting before the recursive parser runs.
inline bool depth_within(oyama::string_view text, std::size_t max_depth) {
    std::size_t depth = 0;
    bool in_string = false;
    bool escaped = false;
    for (const char ch : text) {
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                in_string = false;
            }
            continue;
        }
        if (ch == '"') {
            in_string = true;
        } else if (ch == '{' || ch == '[') {
            if (++depth > max_depth) {
                return false;
            }
        } else if (ch == '}' || ch == ']') {
            if (depth > 0) {
                --depth;
            }
        }
    }
    return true;
}

} }  // namespace oyama::storage
