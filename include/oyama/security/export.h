#ifndef OYAMA_SECURITY_EXPORT_H
#define OYAMA_SECURITY_EXPORT_H

#ifndef OYAMA_API
#  if defined(_WIN32)
#    define OYAMA_API __declspec(dllexport)
#  else
#    define OYAMA_API __attribute__((visibility("default")))
#  endif
#endif

#ifndef OYAMA_NODISCARD
#  define OYAMA_NODISCARD __attribute__((warn_unused_result))
#endif

#ifndef OYAMA_WARN_UNUSED
#  define OYAMA_WARN_UNUSED __attribute__((warn_unused_result))
#endif

#endif
