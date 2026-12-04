#ifndef OYAMA_COMPAT_ALL_H
#define OYAMA_COMPAT_ALL_H

#if !defined(__cplusplus) || __cplusplus < 202002L
#  error "Oyama requires C++20"
#endif

#include <oyama/compat/attributes.h>
#include <oyama/compat/optional.h>
#include <oyama/compat/string_view.h>
#include <oyama/compat/filesystem.h>
#include <oyama/compat/make_unique.h>
#include <oyama/compat/algorithm.h>

#endif
