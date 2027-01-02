// Each ELF image has its own identity for __cxa_atexit and language TLS.
// The process owns one callback registry, including entries from DSOs.
extern "C" {
[[gnu::visibility("hidden")]] void *__dso_handle = &__dso_handle;
}
