/* Hilfsbibliothek für library_test: eine Funktion und eine Variable. */
#if defined(_WIN32)
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

EXPORT int nhal_plugin_add(int a, int b) { return a + b + 1000; }
EXPORT int nhal_plugin_value = 42;
