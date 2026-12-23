// V8's builtins: machine code that mksnapshot generated (embedded.S), here as
// data, which compile.py takes out of the assembly. Nothing in it needs a
// relocation. V8 calls into it, so its pages become executable at the start.
#include <stdint.h>
#include <stdlib.h>
#include <sys/mman.h>

#define PAGE 4096

extern const uint8_t v8_Default_embedded_blob_code_[];
extern const uint32_t v8_Default_embedded_blob_code_size_;
extern const uint8_t v8_Default_embedded_blob_data_[];
extern const uint32_t v8_Default_embedded_blob_data_size_;

// Whole pages, so that no other data becomes executable.
_Alignas(PAGE) const uint8_t v8_Default_embedded_blob_code_[(EMBEDDED_CODE_SIZE + PAGE - 1) / PAGE * PAGE] = {
#embed "embedded_code.bin"
};
const uint32_t v8_Default_embedded_blob_code_size_ = EMBEDDED_CODE_SIZE;
_Alignas(64) const uint8_t v8_Default_embedded_blob_data_[] = {
#embed "embedded_data.bin"
};
const uint32_t v8_Default_embedded_blob_data_size_ = sizeof v8_Default_embedded_blob_data_;

__attribute__((constructor)) static void make_executable(void) {
  if ((uintptr_t)v8_Default_embedded_blob_code_ % PAGE != 0 ||
      mprotect((void *)v8_Default_embedded_blob_code_, sizeof v8_Default_embedded_blob_code_, PROT_READ | PROT_EXEC) != 0)
    abort();
}
