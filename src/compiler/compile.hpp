// src/compiler/compile.hpp
// Entry points for compiling a resolved .nk program into register bytecode.
#pragma once

#include <keel/core.h>
#include <keel/memory.h>
#include "compiler/bytecode.hpp"
#include <numkit/nk_lang/resolver.hpp>

namespace numkit::nk_lang {

[[nodiscard]] CompiledProgram compileProgram(ResolvedProgram &&resolved,
                                                 keel::Allocator *alloc = nullptr);

} // namespace numkit::nk_lang
