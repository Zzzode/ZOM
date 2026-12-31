// Test-only live module-initialization trace sink for RFC 0070 Stage B.
//
// This translation unit is linked only into layer-4 trace validation programs.
// It is never part of the compiler runtime archive. The generated modules call
// these C ABI functions only when the compiler's env-gated trace seam is
// enabled; default builds do not reference these symbols.

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static FILE* trace_file(void) {
  const char* path = getenv("ZOM_TEST_INIT_TRACE_RAW");
  if (path == NULL || path[0] == '\0') { return NULL; }
  return fopen(path, "a");
}

static void trace_escape(FILE* file, const char* text) {
  if (text == NULL) { return; }
  for (const unsigned char* cursor = (const unsigned char*)text; *cursor != 0; ++cursor) {
    const unsigned char byte = *cursor;
    if (byte == '"' || byte == '\\') {
      fputc('\\', file);
      fputc((int)byte, file);
    } else if (byte >= 0x20 && byte < 0x7f) {
      fputc((int)byte, file);
    } else {
      fprintf(file, "\\u%04x", (unsigned int)byte);
    }
  }
}

static int trace_finish(FILE* file) {
  if (file == NULL) { return 0; }
  const int flushed = fflush(file) == 0;
  const int closed = fclose(file) == 0;
  return flushed && closed;
}

void zom_test_init_trace_module_call(const char* symbol) {
  FILE* file = trace_file();
  if (file == NULL) { return; }
  fputs("{\"event\":\"live:module_call\",\"symbol\":\"", file);
  trace_escape(file, symbol);
  fputs("\"}\n", file);
  (void)trace_finish(file);
}

void zom_test_init_trace_module_complete(const char* symbol) {
  FILE* file = trace_file();
  if (file == NULL) { return; }
  fputs("{\"event\":\"live:module_complete\",\"symbol\":\"", file);
  trace_escape(file, symbol);
  fputs("\"}\n", file);
  (void)trace_finish(file);
}

void zom_test_init_trace_action_complete(const char* symbol, uint32_t sourceOrdinal) {
  FILE* file = trace_file();
  if (file == NULL) { return; }
  fputs("{\"event\":\"live:action_complete\",\"symbol\":\"", file);
  trace_escape(file, symbol);
  fprintf(file, "\",\"sourceOrdinal\":%u}\n", (unsigned int)sourceOrdinal);
  (void)trace_finish(file);
}

void zom_test_init_trace_entry(const char* entry) {
  FILE* file = trace_file();
  if (file == NULL) { return; }
  fputs("{\"event\":\"live:entry_call\",\"entry\":\"", file);
  trace_escape(file, entry);
  fputs("\"}\n", file);
  (void)trace_finish(file);
}

void zom_test_init_trace_fallback(uint32_t kind) {
  FILE* file = trace_file();
  if (file == NULL) { return; }
  const char* name = kind == 1 ? "let" : (kind == 2 ? "mut" : (kind == 3 ? "const" : "unknown"));
  fprintf(file, "{\"event\":\"live:fallback_load\",\"kind\":\"%s\"}\n", name);
  (void)trace_finish(file);
}

void zom_test_init_trace_coordinator_return(int32_t exitCode) {
  FILE* file = trace_file();
  if (file == NULL) { return; }
  fprintf(file, "{\"event\":\"live:coordinator_return\",\"exitCode\":%d}\n", (int)exitCode);
  (void)trace_finish(file);
}
