# `numkit/nk_lang`

[![License: 0BSD](https://img.shields.io/badge/License-0BSD-blue.svg)](LICENSE)

NK (`.nk`) language frontend, resolver, bytecode VM, FFI runtime, typed native module API, and stateful REPL session for NumKit. AOT code generation lives in `numkit/nk_codegen`, and the GuiKit UI host lives in `numkit/nk_ui`.

## Targets

- `numkit_nk_lang` (`numkit::nk_lang`) — Lexer, parser, resolver, bytecode compiler, stack VM, borrow/defer runtime, native FFI bridge, native module builder, stateful `ReplSession`, debugger backend, and `ILanguageBackend` implementation.

## Architecture

`nk_lang` is an independent L2 vertical slice depending only on L1 (`numkit_engine`) and L0 (`keel`, `numkit_value`, `numkit_sys`). It has zero dependencies on `codegen`, `m_lang`, `nk_ui`, or `bundle`.

Internal DAG (`src/`):
- `frontend/` -> `{}`
- `compiler/` -> `frontend/`, `vm/`
- `vm/` -> `frontend/`, `compiler/`

All sources and public headers strictly follow `keel` guidelines (zero STL / `std::`, zero raw integer or floating-point types, zero warnings).

## Build & Test

```bash
cmake -S . -B build -DNUMKIT_BUILD_TESTS=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

## SAST Tools

[PVS-Studio](https://pvs-studio.com/en/pvs-studio/?utm_source=website&utm_medium=github&utm_campaign=open_source) — static analyzer for C, C++, C#, and Java code.
