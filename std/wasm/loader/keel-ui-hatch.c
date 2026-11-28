/* Compile with clang --target=wasm32-unknown-unknown -ffreestanding -c.
 * Pass the resulting object to keelc with --link-lib. Use createHtmlHatches
 * from keel-ui-resume.mjs to supply the imports under "keel:ui".
 */
#include <stdint.h>

#define HTML_IMPORT(symbol) __attribute__((import_module("keel:ui"), import_name(#symbol)))

HTML_IMPORT(keel_ui_hatch_acquire)
extern int64_t html_acquire(int64_t key, uint32_t kind);

HTML_IMPORT(keel_ui_hatch_resolve)
extern uint64_t html_resolve(int64_t lease, uint32_t kind);

HTML_IMPORT(keel_ui_hatch_release)
extern void html_release(int64_t lease);

int64_t keel_ui_hatch_acquire(int64_t key, uint32_t kind) {
    return html_acquire(key, kind);
}

uint64_t keel_ui_hatch_resolve(int64_t lease, uint32_t kind) {
    return html_resolve(lease, kind);
}

void keel_ui_hatch_release(int64_t lease) {
    html_release(lease);
}
