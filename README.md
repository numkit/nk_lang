# `numkit/nk_lang`

[![License: 0BSD](https://img.shields.io/badge/License-0BSD-blue.svg)](LICENSE)

NK (`.nk`) language frontend, resolver, bytecode VM, FFI runtime, and pure-`keel` C++20 AOT codegen backend for NumKit.

## Targets

- `numkit_nk_lang` (`numkit::nk_lang`) — Lexer, parser, resolver, bytecode compiler, stack VM, borrow/defer runtime, native FFI bridge, debugger backend, and `ILanguageBackend` implementation.
- `numkit_nk_lang_codegen` (`numkit::nk_lang_codegen`) — Pure-`keel` C++20 AOT emitter, zero-alloc kernel generation, task/FFI lowering, and `IAotLanguageBackend` registration (`NUMKIT_NK_LANG_BUILD_CODEGEN=ON`).

## Architecture

`nk_lang` is an independent L2 vertical slice depending only on L1 (`numkit_engine`, optionally `numkit_codegen_core`) and L0 (`keel`, `numkit_value`, `numkit_sys`). It has zero dependencies on `m_lang` or `bundle`.

Internal DAG (`src/`):
- `frontend/` -> `{}`
- `codegen/` -> `{}` (public API + `numkit_codegen_core`)
- `compiler/` -> `frontend/`, `vm/`
- `vm/` -> `frontend/`, `compiler/`

All sources and public headers strictly follow `keel` guidelines (zero STL / `std::`, zero raw integer or floating-point types, zero warnings).

## Build & Test

```bash
cmake -S . -B build -DNUMKIT_BUILD_TESTS=ON -DNUMKIT_NK_LANG_BUILD_CODEGEN=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```
