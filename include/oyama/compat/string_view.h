#ifndef OYAMA_COMPAT_STRING_VIEW_H
#define OYAMA_COMPAT_STRING_VIEW_H

#include <string_view>

namespace oyama {
/// Standard string view.  Never construct it from a null pointer with n > 0.
using std::string_view;
}

#endif
