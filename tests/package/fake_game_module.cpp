// Stands in for a prepared game module; it says it was compiled from whatever
// executables XENON_TEST_REVISIONS names.

#include <cstdlib>

#if defined(_WIN32)
#define EXPORT extern "C" __declspec(dllexport)
#else
#define EXPORT extern "C" __attribute__((visibility("default")))
#endif

EXPORT const char* Xenon_SupportedExecutableRevisions() {
#if defined(_MSC_VER)
#pragma warning(suppress : 4996)
#endif
  const char* revisions = std::getenv("XENON_TEST_REVISIONS");
  return revisions ? revisions : "";
}
