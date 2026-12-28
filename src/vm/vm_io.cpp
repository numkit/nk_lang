// src/vm/vm_io.cpp
// Core .nk VFS `io` module primitives (exists, readText, writeText, readBytes, writeBytes, open).
// Higher-level functions (readmatrix, readtable, fopen, save, load, ...) delegate to modules/io in Engine.
#include "vm/vm.hpp"
#include <numkit/engine/spi/engine_impl.hpp>
#include <numkit/engine/spi/session_context.hpp>
#include <numkit/value/error.hpp>

#include <keel/format.h>

namespace numkit::nk_lang {

keel::Array<Value> Vm::callIoStdMod(keel::StringRef fnName, keel::ArrayRef<Value> args,
                                    keel::u32 /*nRequested*/, bool &outHandled)
{
    outHandled = false;
    keel::Array<Value> out;
    auto ret1 = [&](Value v) {
        outHandled = true;
        out.push_back(keel::move(v));
        return keel::move(out);
    };

    if (fnName == "exists" && !args.empty()) {
        const auto rp = eng_.session->resolvePath(args[0].toString().as_ref());
        return ret1(Value::logicalScalar(rp.fs && rp.fs->exists(rp.path.as_ref())));
    }
    if (fnName == "readText" && !args.empty()) {
        const auto rp = eng_.session->resolvePath(args[0].toString().as_ref());
        if (!rp.fs || !rp.fs->exists(rp.path.as_ref()))
            throw Error(keel::format("File not found: {}", args[0].toString()), 0, 0, "", "", "nk:io_not_found");
        return ret1(makeStr(rp.fs->readFile(rp.path.as_ref())));
    }
    if (fnName == "writeText" && args.size() >= 2u) {
        const auto rp = eng_.session->resolvePath(args[0].toString().as_ref());
        if (rp.fs) rp.fs->writeFile(rp.path.as_ref(), args[1].toString().as_ref());
        outHandled = true;
        return out;
    }
    if (fnName == "readBytes" && !args.empty()) {
        const auto rp = eng_.session->resolvePath(args[0].toString().as_ref());
        if (!rp.fs || !rp.fs->exists(rp.path.as_ref()))
            throw Error(keel::format("File not found: {}", args[0].toString()), 0, 0, "", "", "nk:io_not_found");
        const keel::String raw = rp.fs->readFileBytes(rp.path.as_ref());
        Value m = Value::rankedMatrixUninit(1u, raw.size(), ValueType::UINT8);
        for (keel::usize i = 0u; i < raw.size(); ++i)
            setElem(m, i, Value::intScalar(keel::as<keel::u8>(raw[i])));
        return ret1(m);
    }
    if (fnName == "writeBytes" && args.size() >= 2u) {
        const auto rp = eng_.session->resolvePath(args[0].toString().as_ref());
        keel::String raw;
        for (keel::usize i = 0u; i < args[1].numel(); ++i)
            raw.push_back(keel::as<char>(keel::as<keel::u8>(readU64(getElem(args[1], i)))));
        if (rp.fs) rp.fs->writeFileBytes(rp.path.as_ref(), raw.as_ref());
        outHandled = true;
        return out;
    }
    if (fnName == "open" && !args.empty()) {
        const keel::String path = args[0].toString();
        const keel::String mode = args.size() >= 2u ? args[1].toString() : keel::String::from("r");
        const auto rp = eng_.session->resolvePath(path.as_ref());
        auto st = keel::make_arc<IoFileState>();
        st->isOpen = true;
        st->vfs = rp.fs;
        st->path = rp.path.clone();
        st->mode = mode.clone();
        st->binary = (mode.as_ref().find('b') != keel::npos);
        st->appendMode = (mode.as_ref().find('a') != keel::npos);
        st->writable = (mode.as_ref().find('w') != keel::npos || st->appendMode);
        if (!st->writable) {
            if (!rp.fs || !rp.fs->exists(rp.path.as_ref()))
                throw Error(keel::format("File not found: {}", path), 0, 0, "", "", "nk:io_not_found");
            st->readBuf = st->binary ? rp.fs->readFileBytes(rp.path.as_ref()) : rp.fs->readFile(rp.path.as_ref());
        } else {
            if (st->appendMode && rp.fs && rp.fs->exists(rp.path.as_ref()))
                st->writeBuf = st->binary ? rp.fs->readFileBytes(rp.path.as_ref()) : rp.fs->readFile(rp.path.as_ref());
            if (mode.as_ref().find('w') != keel::npos)
                st->dirty = true;
        }
        return ret1(makeIoFile(keel::move(st)));
    }
    return out;
}

} // namespace numkit::nk_lang
