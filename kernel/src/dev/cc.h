#pragma once

#include <stddef.h>

/* Compiles C source string into a standalone Ring-3 ELF64 executable written to out_vfs_path.
 * Returns 0 on success (with summary in diag_out), or < 0 on compile/VFS error. */
int cc_compile_source(const char *src, const char *out_vfs_path,
                      char *diag_out, size_t diag_cap);

/* Reads source from src_vfs_path and compiles into out_vfs_path. */
int cc_compile_file(const char *src_vfs_path, const char *out_vfs_path,
                    char *diag_out, size_t diag_cap);
