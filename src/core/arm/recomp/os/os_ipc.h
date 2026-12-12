// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* A request's words read in order, and its answer's words written in order. The emulator's services are written
   this way (pop the parameters, make a builder, push the answer): with these two, one of its handlers ports line by
   line onto the raw command buffer (os.h's Request). What each call does to the buffer is what the emulator's
   helpers do, down to what is left in the unused bytes of a word. */

#pragma once

#include <cstring>
#include <type_traits>
#include <vector>
#include "core/arm/recomp/os/os.h"
#include "core/types3ds/result.h"

namespace Os {

/// A buffer of the game's memory that a request points at.
struct Mapped {
    Host* os = nullptr;
    u32 descriptor = 0, addr = 0;
    std::size_t GetSize() const {
        return MappedSize(descriptor);
    }
    void Read(void* out, std::size_t offset, std::size_t size) {
        os->ReadBlock(addr + static_cast<u32>(offset), out, static_cast<u32>(size));
    }
    void Write(const void* in, std::size_t offset, std::size_t size) {
        os->WriteBlock(addr + static_cast<u32>(offset), in, static_cast<u32>(size));
    }
};

/// An event a service holds: signalled and cleared the way the emulator's services write it.
struct Ev {
    Host* os = nullptr;
    Obj obj;
    void Signal() {
        os->Signal(obj);
    }
    void Clear() {
        os->Clear(obj);
    }
    Ev* operator->() {
        return this;
    }
};

class Rb {
public:
    Rb(Request& r_, u32 normal, u32 translate) : r(r_), c(r_.cmd) {
        c[0] = (c[0] & 0xFFFF0000u) | (normal << 6) | translate;
    }
    template <typename T>
    void Push(T value) {
        if constexpr (std::is_same_v<T, Result>) {
            c[i++] = value.raw;
        } else if constexpr (std::is_same_v<T, bool>) {
            c[i++] = value ? 1 : 0;
        } else if constexpr (std::is_same_v<T, float>) {
            std::memcpy(&c[i++], &value, 4);
        } else if constexpr (sizeof(T) == 8) {
            c[i++] = static_cast<u32>(static_cast<u64>(value));
            c[i++] = static_cast<u32>(static_cast<u64>(value) >> 32);
        } else {
            c[i++] = static_cast<u32>(value);
        }
    }
    template <typename T>
    void PushEnum(T value) {
        Push(static_cast<std::underlying_type_t<T>>(value));
    }
    template <typename T>
    void PushRaw(const T& value) {
        std::memcpy(c + i, &value, sizeof(T));
        i += (sizeof(T) + 3) / 4;
    }
    void PushCopyObjects(const Obj& a) {
        c[i++] = CopyHandles(1);
        c[i++] = r.os.Give(a);
    }
    void PushCopyObjects(const Ev& a) {
        PushCopyObjects(a.obj);
    }
    void PushCopyObjects(const Obj& a, const Obj& b) {
        c[i++] = CopyHandles(2);
        c[i++] = r.os.Give(a);
        c[i++] = r.os.Give(b);
    }
    /// "No object": the place of a handle, empty.
    void PushNoObject() {
        c[i++] = CopyHandles(1);
        c[i++] = 0;
    }
    /// Words left as they are (or zeroed).
    void Skip(u32 words, bool zero) {
        if (zero) {
            std::memset(c + i, 0, words * 4);
        }
        i += words;
    }
    void PushMappedBuffer(const Mapped& buffer) {
        c[i++] = buffer.descriptor;
        c[i++] = buffer.addr;
    }
    /// The bytes go to where the game set aside receive buffer `id`.
    void PushStaticBuffer(const std::vector<u8>& bytes, u8 id) {
        const u32 addr = r.StaticAddr(id, nullptr);
        if (addr && !bytes.empty()) {
            r.os.WriteBlock(addr, bytes.data(), static_cast<u32>(bytes.size()));
        }
        c[i++] = StaticBuffer(static_cast<u32>(bytes.size()), id);
        c[i++] = addr;
    }

private:
    Request& r;
    u32* c;
    u32 i = 1;
};

class Rp {
public:
    explicit Rp(Request& r_) : r(r_), c(r_.cmd) {}
    template <typename T>
    T Pop() {
        if constexpr (std::is_same_v<T, bool>) {
            return (c[i++] & 0xFF) != 0;
        } else if constexpr (std::is_same_v<T, Result>) {
            return Result{c[i++]};
        } else if constexpr (std::is_same_v<T, float>) {
            float v;
            std::memcpy(&v, &c[i++], 4);
            return v;
        } else if constexpr (sizeof(T) == 8) {
            const u64 low = c[i++], high = c[i++];
            return static_cast<T>(low | (high << 32));
        } else {
            T v;
            std::memcpy(&v, &c[i++], sizeof(T)); // (a byte or a half word: the low part of its word)
            return v;
        }
    }
    template <typename T>
    T PopEnum() {
        return static_cast<T>(Pop<std::underlying_type_t<T>>());
    }
    template <typename T>
    void PopRaw(T& value) {
        std::memcpy(&value, c + i, sizeof(T));
        i += (sizeof(T) + 3) / 4;
    }
    template <typename T>
    T PopRaw() {
        T value;
        PopRaw(value);
        return value;
    }
    /// "The calling process": a marker and a word the kernel fills in.
    u32 PopPID() {
        i += 2;
        return r.os.ProcessId();
    }
    /// A handle the game passes (a marker, then the handle).
    Obj PopObject() {
        i++;
        return r.os.Take(c[i++]);
    }
    Mapped PopMappedBuffer() {
        Mapped buffer;
        buffer.os = &r.os;
        buffer.descriptor = c[i++];
        buffer.addr = c[i++];
        return buffer;
    }
    /// A small buffer the game sends along: its bytes.
    std::vector<u8> PopStaticBuffer() {
        const u32 descriptor = c[i++], addr = c[i++];
        std::vector<u8> bytes(StaticSize(descriptor));
        if (!bytes.empty()) {
            r.os.ReadBlock(addr, bytes.data(), static_cast<u32>(bytes.size()));
        }
        return bytes;
    }
    void Skip(u32 words, bool) {
        i += words;
    }
    Rb MakeBuilder(u32 normal, u32 translate) {
        return Rb(r, normal, translate);
    }

private:
    Request& r;
    u32* c;
    u32 i = 1;
};

} // namespace Os
