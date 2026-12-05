#include "runtime/runtime_abi.hpp"
#include <array>
#include <cerrno>
#include <cstring>
#include <map>
#include <set>
#include <sstream>
#include <sys/uio.h>
#include <unistd.h>

namespace het::runtime {
bool ReadMetadata(uintptr_t address, void* out, size_t length, std::string& error) {
    // Read only the individual words identified by the runtime's own access
    // path. A short/unmapped read is a startup error, never a guessed layout.
    // The kernel read uses an untagged address. Keep the original tagged
    // metadata pointers and copied values for identity comparisons.
#if defined(__aarch64__)
    const uintptr_t read_address = address & UINT64_C(0x00ffffffffffffff);
#else
    const uintptr_t read_address = address;
#endif
    const iovec local{out, length};
    const iovec remote{reinterpret_cast<void*>(read_address), length};
    const ssize_t count = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
    const int read_errno = count < 0 ? errno : 0;
    if (count >= 0 && static_cast<size_t>(count) == length) return true;
    if (error.empty()) {
        std::ostringstream message;
        message << "process_vm_readv(self) address=0x" << std::hex << address
                << " read_address=0x" << read_address << std::dec
                << " requested=" << length << " returned=" << count;
        if (count < 0) message << " errno=" << read_errno << " (" << std::strerror(read_errno) << ")";
        else message << " (short read)";
        error = message.str();
    }
    return false;
}
namespace {
int64_t Signed(uint64_t value, unsigned bits) {
    const uint64_t sign = uint64_t{1} << (bits - 1);
    return static_cast<int64_t>((value ^ sign) - sign);
}
uintptr_t Branch(uintptr_t pc, uint32_t w) { return pc + Signed(w & 0x03ffffff, 26) * 4; }
bool Mov(uint32_t w) { return (w & 0xffe0ffe0) == 0xaa0003e0; }
bool MovWord(uint32_t w) { return (w & 0xffe0ffe0) == 0x2a0003e0; }
bool Hint(uint32_t w) { return w == 0xd503201f || w == 0xd503233f || w == 0xd50323bf || w == 0xd503245f; }
bool Ret(uint32_t w) { return w == 0xd65f03c0 || w == 0xd65f0bff || w == 0xd65f0fff; }
bool LoadUnsigned(uint32_t w) { return (w & 0x3fc00000) == 0x39400000; }
// Integer W/X pairs and zero-extending scalar loads/stores only. Signed
// loads, SIMD accesses and unprivileged/non-temporal forms are not modeled.
bool Pair(uint32_t w) { return (w & 0x7e000000) == 0x28000000 && ((w >> 23) & 3) != 0; }
bool Unscaled(uint32_t w) { return (w & 0x3fa00000) == 0x38000000 && ((w >> 10) & 3) != 2; }
bool AddImmediate(uint32_t w) { return (w & 0x7f800000) == 0x11000000; }
bool AddRegister(uint32_t w) { return (w & 0x7f200000) == 0x0b000000; }
bool LogicalImmediate(uint32_t w) { return (w & 0x1f800000) == 0x12000000; }

struct Code {
    const LoadedImage& image;
    std::string& error;
    std::map<uintptr_t, EhFrameFunctionBounds> functions;
    bool Fail(const char* message, uintptr_t pc = 0, uint32_t word = 0) {
        if (error.empty()) {
            std::ostringstream out; out << "IL2CPP ABI: " << message << " at 0x" << std::hex << pc;
            if (word) out << " instruction=0x" << word;
            error = out.str();
        }
        return false;
    }
    bool Function(uintptr_t address, EhFrameFunctionBounds& bounds) {
        auto it = functions.find(address);
        if (it != functions.end()) { bounds = it->second; return true; }
        if (!image.Bounds(address, bounds, error)) return false;
        if ((bounds.end - bounds.start) % 4 || bounds.end - bounds.start > 65536)
            return Fail("unsupported function extent", address);
        functions.emplace(address, bounds);
        return true;
    }
    bool Word(const EhFrameFunctionBounds& b, uintptr_t pc, uint32_t& word) {
        if ((pc & 3) || pc < b.start || pc >= b.end || b.end - pc < 4 || !image.Executable(pc))
            return Fail("control transfer outside trusted function", pc);
        std::memcpy(&word, reinterpret_cast<const void*>(pc), 4);
        return true;
    }
};

// Invocation provenance is deliberately small: only the three input values
// and pointer-width fields of the original MethodInfo can prove an invoker.
enum class Origin { Unknown, Method, Object, Args, Exception, Field, Stack };
struct Source { Origin origin = Origin::Unknown; size_t offset = 0; };
struct InvokeState {
    uintptr_t pc = 0;
    std::array<Source, 32> regs{};
    std::set<uintptr_t> path;
};
struct InvokeProof {
    Code& code;
    std::set<std::pair<size_t, size_t>> candidates;
    std::set<uintptr_t> forwarded;
    size_t steps = 0;
    bool Analyze(uintptr_t entry, unsigned depth = 0) {
        if (depth > 3) return code.Fail("invocation forwarding depth", entry);
        EhFrameFunctionBounds bounds;
        if (!code.Function(entry, bounds)) return false;
        InvokeState initial; initial.pc = entry;
        initial.regs[0].origin = Origin::Method;
        initial.regs[1].origin = Origin::Object;
        initial.regs[2].origin = Origin::Args;
        initial.regs[3].origin = Origin::Exception;
        std::vector<InvokeState> pending{initial};
        while (!pending.empty()) {
            auto state = std::move(pending.back()); pending.pop_back();
            for (;;) {
                const uintptr_t pc = state.pc; uint32_t w = 0;
                if (++steps > 8192 || !state.path.insert(pc).second) return code.Fail("invocation control-flow cycle/budget", pc);
                if (!code.Word(bounds, pc, w)) return false;
                state.pc += 4;
                const unsigned rd = w & 31, rn = (w >> 5) & 31, rm = (w >> 16) & 31;
                if (Hint(w)) {
                    if (w == 0xd503233f || w == 0xd50323bf) state.regs[30] = {};
                    continue;
                }
                // A normal return before an invoker leaves the caller's
                // continuation unproved. Reject that forwarding shape.
                if (Ret(w)) return code.Fail("invocation path returns before first invoker", pc, w);
                if ((w & 0xfc000000) == 0x14000000) {
                    const auto target = Branch(pc, w);
                    if (target >= bounds.start && target < bounds.end) { state.pc = target; continue; }
                    if (state.regs[0].origin != Origin::Method || state.regs[1].origin != Origin::Object
                        || state.regs[2].origin != Origin::Args) return code.Fail("unproved invocation tail forwarding", pc);
                    if (!Analyze(target, depth + 1)) return false;
                    break;
                }
                if ((w & 0xff000010) == 0x54000000 || (w & 0x7e000000) == 0x34000000
                    || (w & 0x7e000000) == 0x36000000) {
                    auto taken = state;
                    const bool test_bit = (w & 0x7e000000) == 0x36000000;
                    taken.pc = pc + Signed((w >> 5) & (test_bit ? 0x3fff : 0x7ffff), test_bit ? 14 : 19) * 4;
                    pending.push_back(std::move(taken));
                    continue;
                }
                if (Mov(w)) { if (rd != 31) state.regs[rd] = rm == 31 ? Source{} : state.regs[rm]; continue; }
                if (LoadUnsigned(w)) {
                    const unsigned width = 1u << (w >> 30);
                    const auto base = rn == 31 ? Source{Origin::Stack} : state.regs[rn];
                    if (rd != 31) state.regs[rd] = width == sizeof(void*) && base.origin == Origin::Method
                        ? Source{Origin::Field, ((w >> 10) & 4095) * width} : Source{};
                    continue;
                }
                if ((w & 0xfc000000) == 0x94000000 || (w & 0xfffffc1f) == 0xd63f0000) {
                    const bool direct = (w & 0xfc000000) == 0x94000000;
                    if (direct) {
                        if (state.regs[0].origin == Origin::Method && state.regs[1].origin == Origin::Object
                            && state.regs[2].origin == Origin::Args) {
                            const auto target = Branch(pc, w);
                            forwarded.insert(target);
                            if (forwarded.size() != 1 || !Analyze(target, depth + 1))
                                return code.Fail("ambiguous invocation forwarding helper", pc);
                            // The forwarded invocation has now been proved.
                            // Its return/exception cleanup is outside this
                            // input-to-first-invoker data-flow slice.
                            break;
                        }
                    } else {
                        const auto fn = state.regs[rn];
                        const auto argument = state.regs[0];
                        if (fn.origin != Origin::Field || argument.origin != Origin::Field
                            || state.regs[1].origin != Origin::Method || fn.offset == argument.offset
                            || state.regs[2].origin != Origin::Object || state.regs[3].origin != Origin::Args)
                            return code.Fail("unproved MethodInfo -> invoker argument flow", pc);
                        candidates.emplace(argument.offset, fn.offset);
                        // All branches before the first invoker are explored;
                        // post-invocation return boxing/stack cleanup cannot
                        // alter the entry argument that was already consumed.
                        break;
                    }
                    for (unsigned i = 0; i <= 18; ++i) state.regs[i] = {};
                    state.regs[30] = {};
                    continue;
                }
                // Only recognized non-control instructions may kill a value.
                // No unsupported instruction is silently treated as preserving it.
                if (Pair(w)) {
                    if (rn != 31 && state.regs[rn].origin != Origin::Stack)
                        return code.Fail("non-stack invocation pair access", pc);
                    if (w & (1u << 22)) { state.regs[rd] = {}; state.regs[(w >> 10) & 31] = {}; }
                    if (((w >> 23) & 3) != 2 && rn != 31) state.regs[rn] = {};
                    continue;
                }
                if (Unscaled(w)) {
                    if (rn != 31 && state.regs[rn].origin != Origin::Stack)
                        return code.Fail("non-stack invocation unscaled access", pc);
                    if (w & (1u << 22)) state.regs[rd] = {};
                    if ((w & (3u << 10)) && rn != 31) state.regs[rn] = {};
                    continue;
                }
                if ((w & 0x3fc00000) == 0x39000000) {
                    if (rn != 31 && state.regs[rn].origin != Origin::Stack && state.regs[rn].origin != Origin::Exception)
                        return code.Fail("unproved invocation memory write", pc);
                    continue;
                }
                if ((w & 0xbf800000) == 0x91000000
                    && (rn == 31 || state.regs[rn].origin == Origin::Stack)) {
                    if (rd != 31) state.regs[rd] = {Origin::Stack, 0};
                    continue;
                }
                if ((w & 0x1f800000) == 0x11000000 || (w & 0x1f000000) == 0x0b000000
                    || (w & 0x1f000000) == 0x0a000000 || LogicalImmediate(w)
                    || (w & 0x1f800000) == 0x12800000 || (w & 0x1f800000) == 0x13000000
                    || (w & 0xfff00000) == 0xd5300000 || (w & 0x9f000000) == 0x90000000) {
                    if (rd != 31) state.regs[rd] = {};
                    continue;
                }
                return code.Fail("unsupported invocation instruction", pc, w);
            }
        }
        return true;
    }
};

// The virtual lookup follows the concrete SavePage metadata branch predicates.
// Object/klass addresses remain symbolic; no fabricated managed object is used.
enum class Kind { Unknown, Number, Method, DeclaringClass, Object, Klass, Address, VtableMethod, Stack };
struct Value {
    Kind kind = Kind::Unknown;
    uint64_t bits = 0;
    bool slot = false;
    size_t slot_field = 0;
    size_t stride = 0;
    size_t table_base = 0;
};
Value Number(uint64_t n) { Value v; v.kind = Kind::Number; v.bits = n; return v; }
bool Mask(uint32_t w, uint64_t& result) {
    unsigned n = (w >> 22) & 1, s = (w >> 10) & 63, r = (w >> 16) & 63;
    const unsigned width = w >> 31 ? 64 : 32;
    unsigned encoded = (n << 6) | ((~s) & 63), len = 0;
    while (encoded >>= 1) ++len;
    if (len < 1 || (1u << len) > width) return false;
    const unsigned size = 1u << len, levels = size - 1;
    s &= levels; r &= levels;
    if (s == levels) return false;
    const uint64_t element_mask = size == 64 ? UINT64_MAX : (uint64_t{1} << size) - 1;
    const uint64_t ones = (uint64_t{1} << (s + 1)) - 1;
    const uint64_t rotated = r == 0 ? ones : ((ones >> r) | (ones << (size - r))) & element_mask;
    result = 0;
    for (unsigned shift = 0; shift < width; shift += size) result |= rotated << shift;
    return true;
}
struct VirtualProof {
    Code& code;
    uintptr_t method, klass;
    size_t object_class_offset = 0;
    size_t steps = 0;
    bool Load(const Value& base, size_t offset, unsigned width, Value& out, uintptr_t pc) {
        if (base.kind == Kind::Object) {
            if (width != sizeof(void*) || offset != object_class_offset)
                return code.Fail("object read differs from object_get_class", pc);
            out = {}; out.kind = Kind::Klass; return true;
        }
        if (base.kind == Kind::Klass || base.kind == Kind::Address) {
            if (base.kind != Kind::Address || !base.slot || width != sizeof(void*)
                || base.stride != 2 * sizeof(void*) || base.bits > UINT32_MAX - offset)
                return code.Fail("unproved klass + MethodInfo slot lookup", pc);
            out = base; out.kind = Kind::VtableMethod;
            out.bits += offset; out.table_base += offset;
            return true;
        }
        if (base.kind == Kind::Stack) { out = {}; return true; }
        if (base.kind != Kind::Method && base.kind != Kind::DeclaringClass)
            return code.Fail("virtual lookup reads an unproved metadata source", pc);
        const uintptr_t address = base.kind == Kind::Method ? method : klass;
        uint64_t value = 0;
        if (offset > UINTPTR_MAX - address) return code.Fail("metadata address overflow", pc);
        std::string read_error;
        if (!ReadMetadata(address + offset, &value, width, read_error))
            return code.Fail(("metadata word unreadable: " + read_error).c_str(), pc);
        out = Number(value);
        if (base.kind == Kind::Method && width == sizeof(void*) && value == klass)
            out.kind = Kind::DeclaringClass;
        if (base.kind == Kind::Method && width == sizeof(uint16_t)) { out.slot = true; out.slot_field = offset; }
        return true;
    }
    bool Execute(uintptr_t entry, std::array<Value, 32> regs, Value& output, unsigned depth = 0) {
        if (depth > 3) return code.Fail("virtual lookup helper depth", entry);
        EhFrameFunctionBounds bounds;
        if (!code.Function(entry, bounds)) return false;
        uintptr_t pc = entry; std::set<uintptr_t> visited;
        bool comparison_known = false, equal = false;
        for (;;) {
            uint32_t w = 0;
            if (++steps > 1024 || !visited.insert(pc).second) return code.Fail("virtual lookup cycle/budget", pc);
            if (!code.Word(bounds, pc, w)) return false;
            const uintptr_t current = pc; pc += 4;
            const unsigned rd = w & 31, rn = (w >> 5) & 31, rm = (w >> 16) & 31;
            auto get = [&](unsigned r) { return r == 31 ? Number(0) : regs[r]; };
            if (Hint(w)) {
                if (w == 0xd503233f || w == 0xd50323bf) regs[30] = {};
                continue;
            }
            if (Ret(w)) { output = regs[0]; return true; }
            if (Mov(w)) { if (rd != 31) regs[rd] = get(rm); continue; }
            if (MovWord(w)) {
                const auto source = get(rm);
                if (source.kind != Kind::Number) return code.Fail("unproved word move in virtual lookup", current);
                if (rd != 31) regs[rd] = Number(static_cast<uint32_t>(source.bits));
                continue;
            }
            if ((w & 0xfc000000) == 0x14000000) {
                const uintptr_t target = Branch(current, w);
                if (target >= bounds.start && target < bounds.end) { pc = target; continue; }
                return Execute(target, regs, output, depth + 1);
            }
            if ((w & 0xff000010) == 0x54000000) {
                const unsigned cond = w & 15;
                if (!comparison_known || cond > 1) return code.Fail("unproved virtual branch condition", current);
                if (equal == (cond == 0)) pc = current + Signed((w >> 5) & 0x7ffff, 19) * 4;
                continue;
            }
            if ((w & 0x7e000000) == 0x34000000 || (w & 0x7e000000) == 0x36000000) {
                const auto tested = get(rd);
                if (tested.kind != Kind::Number) return code.Fail("virtual branch is not metadata-determined", current);
                const bool bit_test = (w & 0x7e000000) == 0x36000000;
                const unsigned bit = ((w >> 26) & 32) | ((w >> 19) & 31);
                const bool nonzero = bit_test ? ((tested.bits >> bit) & 1) :
                    ((w >> 31 ? tested.bits : static_cast<uint32_t>(tested.bits)) != 0);
                if (nonzero == ((w >> 24) & 1))
                    pc = current + Signed((w >> 5) & (bit_test ? 0x3fff : 0x7ffff), bit_test ? 14 : 19) * 4;
                continue;
            }
            if (LoadUnsigned(w)) {
                auto base = rn == 31 ? Value{Kind::Stack} : regs[rn];
                Value value;
                const unsigned width = 1u << (w >> 30);
                if (!Load(base, ((w >> 10) & 4095) * width, width, value, current)) return false;
                if (rd != 31) regs[rd] = value;
                continue;
            }
            if (LogicalImmediate(w)) {
                uint64_t mask = 0;
                if (!Mask(w, mask) || ((w >> 29) & 3) != 0 || get(rn).kind != Kind::Number)
                    return code.Fail("unsupported metadata mask", current, w);
                if (rd != 31) regs[rd] = Number(get(rn).bits & mask);
                continue;
            }
            if (AddImmediate(w) || (w & 0x7f800000) == 0x51000000
                || (w & 0x7f800000) == 0x71000000) {
                const uint64_t immediate = ((w >> 10) & 4095) << (((w >> 22) & 1) ? 12 : 0);
                Value base = rn == 31 ? Value{Kind::Stack} : regs[rn];
                const bool sub = (w >> 30) & 1, flags = (w >> 29) & 1;
                const bool wide = (w >> 31) != 0;
                if (!wide && base.kind != Kind::Number)
                    return code.Fail("word arithmetic truncates a pointer source", current, w);
                if (flags) {
                    if (!sub || rd != 31 || base.kind != Kind::Number)
                        return code.Fail("unsupported metadata comparison", current);
                    equal = (wide ? base.bits : static_cast<uint32_t>(base.bits)) == immediate;
                    comparison_known = true; continue;
                }
                if (rd == 31) {
                    if (base.kind != Kind::Stack) return code.Fail("unproved stack pointer adjustment", current, w);
                    continue;
                }
                if (base.kind == Kind::Stack) { regs[rd] = base; continue; }
                if (base.kind == Kind::Address && !sub) {
                    if (immediate > UINT32_MAX - base.bits) return code.Fail("vtable offset overflow", current);
                    base.bits += immediate; base.table_base += immediate; regs[rd] = base; continue;
                }
                if (base.kind == Kind::Number) {
                    const uint64_t value = sub ? base.bits - immediate : base.bits + immediate;
                    regs[rd] = Number(wide ? value : static_cast<uint32_t>(value)); continue;
                }
                return code.Fail("unproved address arithmetic", current);
            }
            if (AddRegister(w)) {
                const auto base = get(rn), index = get(rm);
                const unsigned shift = (w >> 10) & 63;
                if (!(w >> 31) || ((w >> 22) & 3) != 0 || base.kind != Kind::Klass
                    || index.kind != Kind::Number || !index.slot || shift >= 32
                    || index.bits > (UINT32_MAX >> shift)) return code.Fail("unproved vtable slot scale", current);
                Value value; value.kind = Kind::Address; value.bits = index.bits << shift;
                value.slot = true; value.slot_field = index.slot_field; value.stride = size_t{1} << shift;
                if (rd != 31) regs[rd] = value;
                continue;
            }
            if ((w & 0x7f800000) == 0x52800000) { // MOVZ
                if (!(w >> 31) && ((w >> 21) & 3) >= 2)
                    return code.Fail("invalid word move-wide shift", current, w);
                if (rd != 31) regs[rd] = Number(uint64_t((w >> 5) & 65535) << (((w >> 21) & 3) * 16));
                continue;
            }
            if ((w & 0xfc000000) == 0x94000000) {
                // The only necessary call is a read-only predicate of the
                // original MethodInfo. It is decoded, never executed.
                if (regs[0].kind != Kind::Method) return code.Fail("unproved virtual lookup call", current);
                Value result;
                // BL overwrites LR before the callee observes any register.
                regs[30] = {};
                if (!Execute(Branch(current, w), regs, result, depth + 1) || result.kind != Kind::Number)
                    return code.Fail("virtual lookup helper is not a metadata predicate", current);
                for (unsigned i = 0; i <= 18; ++i) regs[i] = {};
                regs[30] = {};
                regs[0] = result; comparison_known = false; continue;
            }
            if (Pair(w)) {
                if (rn != 31 && regs[rn].kind != Kind::Stack) return code.Fail("non-stack virtual pair access", current);
                if (w & (1u << 22)) { regs[rd] = {}; regs[(w >> 10) & 31] = {}; }
                if (((w >> 23) & 3) != 2 && rn != 31) regs[rn] = {};
                continue;
            }
            if (Unscaled(w)) {
                if (rn != 31 && regs[rn].kind != Kind::Stack) return code.Fail("non-stack virtual unscaled access", current);
                if (w & (1u << 22)) regs[rd] = {};
                if ((w & (3u << 10)) && rn != 31) regs[rn] = {};
                continue;
            }
            if ((w & 0x3fc00000) == 0x39000000 && (rn == 31 || regs[rn].kind == Kind::Stack)) continue;
            return code.Fail("unsupported virtual lookup instruction", current, w);
        }
    }
};

bool ObjectClassOffset(Code& code, uintptr_t address, size_t& offset, unsigned depth = 0) {
    if (depth > 3) return code.Fail("object_get_class forwarding depth", address);
    EhFrameFunctionBounds bounds; if (!code.Function(address, bounds)) return false;
    uint32_t w = 0;
    if (!code.Word(bounds, address, w)) return false;
    if ((w & 0xfc000000) == 0x14000000 && bounds.end - bounds.start == 4)
        return ObjectClassOffset(code, Branch(address, w), offset, depth + 1);
    // A public, input-object -> pointer-field -> return accessor supplies the
    // object klass offset. No Il2CppObject structure definition is compiled in.
    if (!LoadUnsigned(w) || (w >> 30) != 3 || (w & 31) != 0 || ((w >> 5) & 31) != 0
        || bounds.end - bounds.start != 8) return code.Fail("unsupported object_get_class accessor", address);
    offset = ((w >> 10) & 4095) * sizeof(void*);
    if (!code.Word(bounds, address + 4, w) || !Ret(w)) return code.Fail("object_get_class accessor has extra effects", address);
    return true;
}
} // namespace

bool ResolveMethodPointerOffset(const LoadedImage& image, uintptr_t invoke, size_t& offset, std::string& error) {
    Code code{image, error, {}};
    InvokeProof proof{code, {}, {}, 0};
    if (!proof.Analyze(invoke)) return false;
    if (proof.candidates.size() != 1) return code.Fail("MethodInfo entry/invoker fields are absent or ambiguous", invoke);
    offset = proof.candidates.begin()->first;
    return true;
}
bool ResolveSaveVtableOffsets(const LoadedImage& image, uintptr_t virtual_method, uintptr_t object_class,
                             const void* method, void* declaring_class, uintptr_t entry,
                             uint32_t& pointer_offset, uint32_t& info_offset, std::string& error) {
    Code code{image, error, {}};
    VirtualProof proof{code, reinterpret_cast<uintptr_t>(method), reinterpret_cast<uintptr_t>(declaring_class)};
    if (!ObjectClassOffset(code, object_class, proof.object_class_offset)) return false;
    std::array<Value, 32> regs{}; regs[0].kind = Kind::Object; regs[1].kind = Kind::Method;
    Value result;
    if (!proof.Execute(virtual_method, regs, result)) return false;
    if (result.kind != Kind::VtableMethod || result.stride != 2 * sizeof(void*)
        || result.bits < sizeof(void*) || result.bits > UINT32_MAX || result.bits % sizeof(void*))
        return code.Fail("virtual lookup did not return the indexed MethodInfo pair", virtual_method);
    uintptr_t actual_method = 0, actual_entry = 0;
    std::string read_error;
    if (!ReadMetadata(proof.klass + result.bits, &actual_method, sizeof(actual_method), read_error)
        || !ReadMetadata(proof.klass + result.bits - sizeof(void*), &actual_entry, sizeof(actual_entry), read_error))
        return code.Fail(("SavePage virtual pair read failed: " + read_error).c_str(), virtual_method);
    if (actual_method != proof.method || actual_entry != entry || !image.Executable(actual_entry))
        return code.Fail("SavePage virtual pair differs from exact metadata method/entry", virtual_method);
    info_offset = static_cast<uint32_t>(result.bits);
    pointer_offset = info_offset - sizeof(void*);
    return true;
}
} // namespace het::runtime
