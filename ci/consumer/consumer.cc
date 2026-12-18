// Checks that we're linked to gperftools and that malloc is actually
// tcmalloc.
#include <gperftools/malloc_extension.h>
#include <gperftools/tcmalloc.h>
#ifdef HAVE_PROFILER
#include <gperftools/profiler.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t AllocatedBytes() {
  size_t value = 0;
  if (!MallocExtension::instance()->GetNumericProperty(
          "generic.current_allocated_bytes", &value)) {
    fprintf(stderr, "FAIL: tcmalloc isn't active\n");
    exit(1);
  }
  return value;
}

int main() {
  size_t before = AllocatedBytes();
  void* volatile p = malloc(16 << 20);
  size_t after = AllocatedBytes();
  free(p);
  if (after < before + (16 << 20)) {
    fprintf(stderr, "FAIL: malloc doesn't go to tcmalloc (%zu -> %zu)\n", before, after);
    return 1;
  }
#ifdef HAVE_PROFILER
  ProfilerState state;
  ProfilerGetCurrentState(&state);
#endif
  // Catches picking up some other (e.g. system's) gperftools at run time.
  const char* version = tc_version(nullptr, nullptr, nullptr);
  if (strcmp(version, TC_VERSION_STRING) != 0) {
    fprintf(stderr, "FAIL: built against %s, but running with %s\n", TC_VERSION_STRING, version);
    return 1;
  }
  printf("OK: %s\n", version);
  return 0;
}
