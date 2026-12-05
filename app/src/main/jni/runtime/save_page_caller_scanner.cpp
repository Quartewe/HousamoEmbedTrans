#include "runtime/save_page_caller_scanner.hpp"

#include <cstring>
#include <limits>
#include <vector>

namespace het::runtime {
namespace {

constexpr size_t kMaxTrustedInstructions = 0x10000; // 256 KiB sanity cap
constexpr size_t kMaxVtableBacktrackSteps = 64;
constexpr uint32_t kMaxVtableByteOffset = 0x7FF8;

// DWARF Exception Header pointer encoding constants.
constexpr uint8_t kDwEhPeAbsptr = 0x00;
constexpr uint8_t kDwEhPeUleb128 = 0x01;
constexpr uint8_t kDwEhPeUdata2 = 0x02;
constexpr uint8_t kDwEhPeUdata4 = 0x03;
constexpr uint8_t kDwEhPeUdata8 = 0x04;
constexpr uint8_t kDwEhPeSleb128 = 0x09;
constexpr uint8_t kDwEhPeSdata2 = 0x0A;
constexpr uint8_t kDwEhPeSdata4 = 0x0B;
constexpr uint8_t kDwEhPeSdata8 = 0x0C;
constexpr uint8_t kDwEhPePcrel = 0x10;
constexpr uint8_t kDwEhPeDatarel = 0x30;
constexpr uint8_t kDwEhPeIndirect = 0x80;
constexpr uint8_t kDwEhPeOmit = 0xFF;

bool ReadMappedBytes(
    const MappedMemoryRange* ranges,
    size_t range_count,
    uintptr_t vaddr,
    size_t len,
    void* out) {
    if (!ranges || range_count == 0 || !out)
        return false;
    if (len == 0)
        return true;
    if (vaddr > std::numeric_limits<uintptr_t>::max() - len)
        return false;
    const uintptr_t end = vaddr + len;
    for (size_t i = 0; i < range_count; ++i) {
        const auto& r = ranges[i];
        if (!r.data || r.vaddr_end <= r.vaddr_start)
            continue;
        if (vaddr >= r.vaddr_start && end <= r.vaddr_end) {
            std::memcpy(out, r.data + (vaddr - r.vaddr_start), len);
            return true;
        }
    }
    return false;
}

template <typename T>
bool ReadMappedValue(
    const MappedMemoryRange* ranges,
    size_t range_count,
    uintptr_t vaddr,
    T* out) {
    return ReadMappedBytes(ranges, range_count, vaddr, sizeof(T), out);
}

bool ReadUleb128(
    const MappedMemoryRange* ranges,
    size_t range_count,
    uintptr_t* cursor,
    uintptr_t limit,
    uint64_t* out) {
    uint64_t result = 0;
    unsigned shift = 0;
    while (*cursor < limit) {
        uint8_t byte = 0;
        if (!ReadMappedValue(ranges, range_count, *cursor, &byte))
            return false;
        ++(*cursor);
        if (shift >= 64)
            return false;
        if (shift == 63 && (byte & 0x7Eu) != 0)
            return false;
        result |= static_cast<uint64_t>(byte & 0x7Fu) << shift;
        if ((byte & 0x80u) == 0) {
            *out = result;
            return true;
        }
        shift += 7;
    }
    return false;
}

bool ReadSleb128(
    const MappedMemoryRange* ranges,
    size_t range_count,
    uintptr_t* cursor,
    uintptr_t limit,
    int64_t* out) {
    uint64_t result = 0;
    unsigned shift = 0;
    uint8_t byte = 0;
    while (*cursor < limit) {
        if (!ReadMappedValue(ranges, range_count, *cursor, &byte))
            return false;
        ++(*cursor);
        if (shift >= 64)
            return false;
        if (shift == 63 && byte != 0x00u && byte != 0x7Fu)
            return false;
        result |= static_cast<uint64_t>(byte & 0x7Fu) << shift;
        shift += 7;
        if ((byte & 0x80u) == 0) {
            if (shift < 64 && (byte & 0x40u) != 0) {
                result |= (~uint64_t{0}) << shift;
            }
            *out = static_cast<int64_t>(result);
            return true;
        }
    }
    return false;
}

bool DecodeEhPointer(
    const MappedMemoryRange* ranges,
    size_t range_count,
    uintptr_t* cursor,
    uintptr_t limit,
    uint8_t encoding,
    uintptr_t datarel_base,
    bool apply_relativity,
    uintptr_t* out_value) {
    if (encoding == kDwEhPeOmit)
        return false;
    const uintptr_t field_vaddr = *cursor;
    const uint8_t fmt = encoding & 0x0Fu;
    const uint8_t rel = encoding & 0x70u;
    const bool indirect = (encoding & kDwEhPeIndirect) != 0;

    uint64_t raw_unsigned = 0;
    int64_t raw_signed = 0;
    bool is_signed = false;

    auto read_fixed = [&](auto* val) -> bool {
        if (limit < *cursor || sizeof(*val) > limit - *cursor)
            return false;
        if (!ReadMappedValue(ranges, range_count, *cursor, val))
            return false;
        *cursor += sizeof(*val);
        return true;
    };

    switch (fmt) {
        case kDwEhPeAbsptr: {
            uint64_t v = 0;
            if (!read_fixed(&v))
                return false;
            raw_unsigned = v;
            break;
        }
        case kDwEhPeUleb128: {
            if (!ReadUleb128(ranges, range_count, cursor, limit, &raw_unsigned))
                return false;
            break;
        }
        case kDwEhPeUdata2: {
            uint16_t v = 0;
            if (!read_fixed(&v))
                return false;
            raw_unsigned = v;
            break;
        }
        case kDwEhPeUdata4: {
            uint32_t v = 0;
            if (!read_fixed(&v))
                return false;
            raw_unsigned = v;
            break;
        }
        case kDwEhPeUdata8: {
            uint64_t v = 0;
            if (!read_fixed(&v))
                return false;
            raw_unsigned = v;
            break;
        }
        case kDwEhPeSleb128: {
            if (!ReadSleb128(ranges, range_count, cursor, limit, &raw_signed))
                return false;
            is_signed = true;
            break;
        }
        case kDwEhPeSdata2: {
            int16_t v = 0;
            if (!read_fixed(&v))
                return false;
            raw_signed = v;
            is_signed = true;
            break;
        }
        case kDwEhPeSdata4: {
            int32_t v = 0;
            if (!read_fixed(&v))
                return false;
            raw_signed = v;
            is_signed = true;
            break;
        }
        case kDwEhPeSdata8: {
            int64_t v = 0;
            if (!read_fixed(&v))
                return false;
            raw_signed = v;
            is_signed = true;
            break;
        }
        default:
            return false;
    }

    uint64_t addr = 0;
    if (!apply_relativity || rel == 0x00u) {
        if (is_signed && raw_signed < 0)
            return false;
        addr = is_signed ? static_cast<uint64_t>(raw_signed) : raw_unsigned;
    } else if (rel == kDwEhPePcrel) {
        if (is_signed) {
            if (raw_signed < 0) {
                const uint64_t mag = static_cast<uint64_t>(-(raw_signed + 1)) + 1u;
                if (mag > field_vaddr)
                    return false;
                addr = static_cast<uint64_t>(field_vaddr) - mag;
            } else {
                const uint64_t mag = static_cast<uint64_t>(raw_signed);
                if (mag > std::numeric_limits<uint64_t>::max() - field_vaddr)
                    return false;
                addr = static_cast<uint64_t>(field_vaddr) + mag;
            }
        } else {
            if (raw_unsigned > std::numeric_limits<uint64_t>::max() - field_vaddr)
                return false;
            addr = static_cast<uint64_t>(field_vaddr) + raw_unsigned;
        }
    } else if (rel == kDwEhPeDatarel) {
        // Only .eh_frame_hdr supplies a known data-relative base. The two
        // supported archives use PC-relative CIE/FDE pointers; do not guess
        // a data base for other CIE/FDE encodings.
        if (datarel_base == 0)
            return false;
        if (is_signed) {
            if (raw_signed < 0) {
                const uint64_t mag = static_cast<uint64_t>(-(raw_signed + 1)) + 1u;
                if (mag > datarel_base)
                    return false;
                addr = static_cast<uint64_t>(datarel_base) - mag;
            } else {
                const uint64_t mag = static_cast<uint64_t>(raw_signed);
                if (mag > std::numeric_limits<uint64_t>::max() - datarel_base)
                    return false;
                addr = static_cast<uint64_t>(datarel_base) + mag;
            }
        } else {
            if (raw_unsigned > std::numeric_limits<uint64_t>::max() - datarel_base)
                return false;
            addr = static_cast<uint64_t>(datarel_base) + raw_unsigned;
        }
    } else {
        return false;
    }

    if (indirect) {
        if (!apply_relativity)
            return false;
        uint64_t deref = 0;
        if (!ReadMappedValue(ranges, range_count, static_cast<uintptr_t>(addr), &deref))
            return false;
        addr = deref;
    }

    *out_value = static_cast<uintptr_t>(addr);
    return true;
}

bool FixedEhEncodingByteSize(uint8_t encoding, size_t* out_size) {
    switch (encoding & 0x0Fu) {
        case kDwEhPeUdata2:
        case kDwEhPeSdata2:
            *out_size = 2;
            return true;
        case kDwEhPeUdata4:
        case kDwEhPeSdata4:
            *out_size = 4;
            return true;
        case kDwEhPeAbsptr:
        case kDwEhPeUdata8:
        case kDwEhPeSdata8:
            *out_size = 8;
            return true;
        default:
            return false;
    }
}

// ---------------------------------------------------------------------------
// ARM64 instruction decoding helpers (pure, bit-exact)
// ---------------------------------------------------------------------------

bool DecodeBlTarget(uintptr_t pc, uint32_t insn, uintptr_t* out_target) {
    // BL imm26: 1001 01 imm26
    if ((insn & 0xFC000000u) != 0x94000000u)
        return false;
    uint64_t imm26 = insn & 0x03FFFFFFu;
    if ((imm26 & 0x02000000u) != 0)
        imm26 |= ~uint64_t{0x03FFFFFFu};
    const uint64_t offset = imm26 << 2;
    *out_target = static_cast<uintptr_t>(static_cast<uint64_t>(pc) + offset);
    return true;
}

bool IsRet(uint32_t insn) {
    // RET {Xn}: 1101 0110 0101 1111 0000 00 Rn 00000
    return (insn & 0xFFFFFC1Fu) == 0xD65F0000u;
}

bool IsBlr(uint32_t insn, uint32_t* out_rn) {
    // BLR Xn: 1101 0110 0011 1111 0000 00 Rn 00000
    if ((insn & 0xFFFFFC1Fu) != 0xD63F0000u)
        return false;
    const uint32_t rn = (insn >> 5) & 0x1Fu;
    if (rn == 31)
        return false;
    *out_rn = rn;
    return true;
}

bool IsControlFlowBoundary(uint32_t insn) {
    // Unconditional branch (B / BL)
    if ((insn & 0x7C000000u) == 0x14000000u)
        return true;
    // Conditional branch (B.cond)
    if ((insn & 0xFF000010u) == 0x54000000u)
        return true;
    // Compare & branch (CBZ / CBNZ)
    if ((insn & 0x7E000000u) == 0x34000000u)
        return true;
    // Test bit & branch (TBZ / TBNZ)
    if ((insn & 0x7E000000u) == 0x36000000u)
        return true;
    // Unconditional branch register (BR / BLR / RET / ERET / DRPS / PAC variants)
    if ((insn & 0xFE000000u) == 0xD6000000u)
        return true;
    // Exception generation (SVC / HVC / SMC / BRK / HLT)
    if ((insn & 0xFF000000u) == 0xD4000000u)
        return true;
    return false;
}

bool DecodeLdr64UnsignedOffset(uint32_t insn, uint32_t* out_rt, uint32_t* out_rn, uint32_t* out_offset) {
    // LDR Xt, [Xn, #pimm] (64-bit unsigned offset): 11 111 0 01 01 imm12 Rn Rt
    if ((insn & 0xFFC00000u) != 0xF9400000u)
        return false;
    *out_rt = insn & 0x1Fu;
    *out_rn = (insn >> 5) & 0x1Fu;
    *out_offset = ((insn >> 10) & 0xFFFu) * 8u;
    return true;
}

bool DecodeLdp64SignedOffset(uint32_t insn, uint32_t* out_rt1, uint32_t* out_rt2, uint32_t* out_rn, int32_t* out_offset) {
    // LDP Xt1, Xt2, [Xn, #simm7*8]: 10 101 0 010 1 imm7 Rt2 Rn Rt1
    if ((insn & 0xFFC00000u) != 0xA9400000u)
        return false;
    int32_t imm7 = static_cast<int32_t>((insn >> 15) & 0x7Fu);
    if ((imm7 & 0x40) != 0)
        imm7 -= 0x80;
    *out_rt1 = insn & 0x1Fu;
    *out_rt2 = (insn >> 10) & 0x1Fu;
    *out_rn = (insn >> 5) & 0x1Fu;
    *out_offset = imm7 * 8;
    return true;
}

bool DecodeMovReg64(uint32_t insn, uint32_t* out_rd, uint32_t* out_rm) {
    // MOV Xd, Xm is encoded as ORR Xd, XZR, Xm (shift == 0, imm6 == 0, rn == 31):
    // 1 01 01010 00 0 Rm 000000 11111 Rd
    if ((insn & 0xFFE0FFE0u) != 0xAA0003E0u)
        return false;
    *out_rd = insn & 0x1Fu;
    *out_rm = (insn >> 16) & 0x1Fu;
    return true;
}

bool DecodeAddImm64(uint32_t insn, uint32_t* out_rd, uint32_t* out_rn, uint32_t* out_imm) {
    // ADD Xd, Xn, #imm12{, LSL #12}: 1 0 0 10001 sh imm12 Rn Rd
    if ((insn & 0xFF800000u) != 0x91000000u)
        return false;
    const uint32_t sh = (insn >> 22) & 1u;
    const uint32_t imm12 = (insn >> 10) & 0xFFFu;
    *out_rd = insn & 0x1Fu;
    *out_rn = (insn >> 5) & 0x1Fu;
    *out_imm = imm12 << (sh ? 12u : 0u);
    return true;
}

// Conservative GPR write check for backward register tracking inside a tiny
// vtable-dispatch basic block. Returns true if the instruction writes to reg
// OR if the instruction encoding is unrecognized (fail-closed).
bool InstructionClobbersGpr(uint32_t insn, uint32_t reg) {
    if (reg >= 31)
        return true;

    // NOP / YIELD only. Other HINT encodings include PAC instructions that
    // write GPRs (for example PACIA1716 writes X17).
    if (insn == 0xD503201Fu || insn == 0xD503203Fu)
        return false;

    // Plain unsigned-offset stores (STR/STRB/STRH/STR W/X): never write a GPR.
    // Pattern: size 111 0 01 00 imm12 Rn Rt
    if ((insn & 0x3FC00000u) == 0x39000000u)
        return false;

    // Plain signed-offset STP (32/64-bit, no writeback): x0 101 0 010 0 imm7 Rt2 Rn Rt1
    if ((insn & 0x7FC00000u) == 0x29000000u)
        return false;

    // Plain unscaled STUR (no writeback): size 111 0 00 00 0 imm9 00 Rn Rt
    if ((insn & 0x3FE00C00u) == 0x38000000u)
        return false;

    // Unsigned-offset loads (LDR/LDRB/LDRH/LDRSW/LDRSH/LDRSB): write Rt only.
    // Pattern: size 111 0 01 opc imm12 Rn Rt where opc != 00
    if ((insn & 0x3F000000u) == 0x39000000u && ((insn >> 22) & 3u) != 0u) {
        return (insn & 0x1Fu) == reg;
    }

    // Signed-offset LDP (32/64-bit, no writeback): write Rt1 and Rt2 only.
    if ((insn & 0x7FC00000u) == 0x29400000u) {
        const uint32_t rt1 = insn & 0x1Fu;
        const uint32_t rt2 = (insn >> 10) & 0x1Fu;
        return rt1 == reg || rt2 == reg;
    }

    // Unscaled LDUR (no writeback): write Rt only.
    if ((insn & 0x3F000C00u) == 0x38000000u && ((insn >> 22) & 3u) != 0u) {
        return (insn & 0x1Fu) == reg;
    }

    // Data processing — immediate:
    // PC-rel ADR / ADRP (op 10000 ... Rd)
    if ((insn & 0x1F000000u) == 0x10000000u) {
        return (insn & 0x1Fu) == reg;
    }
    // Add/Sub immediate (sf op S 100010/1 ... Rd)
    if ((insn & 0x1F000000u) == 0x11000000u) {
        return (insn & 0x1Fu) == reg;
    }
    // Logical immediate (sf opc 100100 ... Rd)
    if ((insn & 0x1F800000u) == 0x12000000u) {
        return (insn & 0x1Fu) == reg;
    }
    // Move wide immediate MOVN / MOVZ / MOVK (sf opc 100101 ... Rd)
    if ((insn & 0x1F800000u) == 0x12800000u) {
        return (insn & 0x1Fu) == reg;
    }
    // Bitfield / Extract (sf opc 10011 ... Rd)
    if ((insn & 0x1F800000u) == 0x13000000u) {
        return (insn & 0x1Fu) == reg;
    }

    // Data processing — register (logical shifted, add/sub shifted/extended, CSEL, etc.):
    // All write Rd = insn & 0x1F only.
    if ((insn & 0x1F000000u) == 0x0A000000u || // Logical (shifted reg)
        (insn & 0x1F000000u) == 0x0B000000u || // Add/Sub (shifted/extended reg)
        (insn & 0x1F200000u) == 0x1A000000u || // Add/Sub carry, CSEL/CSINC/CSINV/CSNEG, 2-src, 1-src
        (insn & 0x1F000000u) == 0x1B000000u) { // 3-src (MADD/MSUB/etc.)
        return (insn & 0x1Fu) == reg;
    }

    // Unrecognized or writeback instruction: conservatively assume clobber.
    return true;
}

// The scanner recognizes only the branch forms present in the supported
// coroutine lowering. An unclassified transfer invalidates the proof.
struct ControlFlow {
    std::vector<std::vector<size_t>> next;
    std::vector<std::vector<size_t>> previous;
};

int64_t SignExtend(uint32_t value, unsigned bits) {
    const int64_t sign = int64_t{1} << (bits - 1u);
    return (static_cast<int64_t>(value) ^ sign) - sign;
}

bool DecodeBranch(uint32_t insn, int64_t* word_offset, bool* conditional) {
    if ((insn & 0xFC000000u) == 0x14000000u) {
        *word_offset = SignExtend(insn & 0x03FFFFFFu, 26);
        *conditional = false;
        return true;
    }
    if ((insn & 0xFF000010u) == 0x54000000u ||
        (insn & 0x7E000000u) == 0x34000000u) {
        *word_offset = SignExtend((insn >> 5) & 0x7FFFFu, 19);
    } else if ((insn & 0x7E000000u) == 0x36000000u) {
        *word_offset = SignExtend((insn >> 5) & 0x3FFFu, 14);
    } else {
        return false;
    }
    *conditional = true;
    return true;
}

bool AddSignedAddress(uintptr_t base, int64_t delta, uintptr_t* out) {
    if (delta < 0) {
        const uint64_t magnitude = static_cast<uint64_t>(-(delta + 1)) + 1u;
        if (magnitude > base)
            return false;
        *out = base - magnitude;
    } else {
        if (static_cast<uint64_t>(delta) > std::numeric_limits<uintptr_t>::max() - base)
            return false;
        *out = base + static_cast<uint64_t>(delta);
    }
    return true;
}

bool DecodeAdr(uintptr_t pc, uint32_t insn, bool page, uint32_t* reg, uintptr_t* value) {
    if ((insn & 0x9F000000u) != (page ? 0x90000000u : 0x10000000u))
        return false;
    const uint32_t imm = ((insn >> 29) & 3u) | (((insn >> 5) & 0x7FFFFu) << 2);
    *reg = insn & 31u;
    return *reg != 31u && AddSignedAddress(page ? (pc & ~uintptr_t{0xFFF}) : pc,
        SignExtend(imm, 21) * (page ? 4096 : 1), value);
}

// CMP Windex,#bound; B.HI default; ... ADRP/ADD table; ADR base;
// LDRB Woffset,[table,Xindex]; ADD target,base,Xoffset,LSL#2; BR target.
// The index is loaded as W immediately before CMP, so its upper bits are zero.
// No alternate entry may bypass that load/guard (checked after all edges exist).
bool DecodeCoroutineSwitch(const SavePageCallerScanInput& input, size_t at,
                           std::vector<size_t>* targets, size_t* guard_start) {
    if (at < 8u)
        return false;
    const uint32_t* w = input.instructions;
    const uint32_t branch_reg = (w[at] >> 5) & 31u;
    uint32_t table_reg = 0, add_rd = 0, add_rn = 0, add_imm = 0, base_reg = 0;
    uintptr_t table = 0, base = 0;
    if (!DecodeAdr(input.function_start + (at - 5u) * 4u, w[at - 5u], true, &table_reg, &table) ||
        !DecodeAddImm64(w[at - 4u], &add_rd, &add_rn, &add_imm) ||
        add_rd != table_reg || add_rn != table_reg ||
        !AddSignedAddress(table, add_imm, &table) ||
        !DecodeAdr(input.function_start + (at - 3u) * 4u, w[at - 3u], false, &base_reg, &base) ||
        base_reg != branch_reg || table_reg == base_reg)
        return false;
    const uint32_t load = w[at - 2u];
    const uint32_t index_reg = (load >> 16) & 31u;
    const uint32_t offset_reg = load & 31u;
    if ((load & 0xFFE0FC00u) != 0x38606800u || ((load >> 5) & 31u) != table_reg ||
        index_reg == 31u || offset_reg == 31u || offset_reg == base_reg ||
        table_reg == index_reg || base_reg == index_reg ||
        w[at - 1u] != (0x8B000800u | (offset_reg << 16) | (base_reg << 5) | branch_reg))
        return false;

    size_t guard = at;
    for (size_t j = at - 5u; j > 1u && at - j <= 32u; --j) {
        const uint32_t insn = w[j - 1u];
        if ((insn & 0xFF00001Fu) == 0x54000008u &&
            (w[j - 2u] & 0xFFC003FFu) == (0x7100001Fu | (index_reg << 5))) {
            guard = j - 2u;
            break;
        }
        if (IsControlFlowBoundary(insn) || InstructionClobbersGpr(insn, index_reg))
            return false;
    }
    if (guard == at || guard == 0u ||
        (w[guard - 1u] & 0xFFC0001Fu) != (0xB9400000u | index_reg))
        return false;
    const int64_t default_index = static_cast<int64_t>(guard + 1u) +
        SignExtend((w[guard + 1u] >> 5) & 0x7FFFFu, 19);
    // The taken B.HI edge must leave the guarded dispatch sequence.
    if (default_index >= static_cast<int64_t>(guard + 2u) &&
        default_index <= static_cast<int64_t>(at))
        return false;
    const size_t count = ((w[guard] >> 10) & 0xFFFu) + 1u;
    if (count > 256u)
        return false;
    uint8_t entries[256] = {};
    if (!ReadMappedBytes(input.ranges, input.range_count, table, count, entries))
        return false;
    for (size_t k = 0; k < count; ++k) {
        uintptr_t dest = 0;
        if (!AddSignedAddress(base, static_cast<int64_t>(entries[k]) * 4, &dest) ||
            dest < input.function_start || (dest - input.function_start) % 4u != 0u ||
            (dest - input.function_start) / 4u >= input.instruction_count)
            return false;
        targets->push_back((dest - input.function_start) / 4u);
    }
    *guard_start = guard - 1u;
    return true;
}

bool BuildControlFlow(const SavePageCallerScanInput& input, ControlFlow* flow) {
    const size_t count = input.instruction_count;
    flow->next.resize(count);
    flow->previous.resize(count);
    std::vector<std::pair<size_t, size_t>> switches;
    auto edge = [&](size_t from, size_t to) {
        for (size_t old : flow->next[from])
            if (old == to)
                return;
        flow->next[from].push_back(to);
        flow->previous[to].push_back(from);
    };
    for (size_t i = 0; i < count; ++i) {
        const uint32_t insn = input.instructions[i];
        // These constant-condition forms are outside the supported lowering.
        // Reject them before creating a fictitious conditional fallthrough.
        if ((((insn & 0x7E000000u) == 0x34000000u ||
              (insn & 0x7E000000u) == 0x36000000u) && (insn & 31u) == 31u) ||
            ((insn & 0xFF000010u) == 0x54000000u && (insn & 14u) == 14u))
            return false;
        int64_t offset = 0;
        bool conditional = false;
        if (DecodeBranch(insn, &offset, &conditional)) {
            const int64_t dest = static_cast<int64_t>(i) + offset;
            if (dest < 0 || static_cast<uint64_t>(dest) >= count)
                return false;
            edge(i, static_cast<size_t>(dest));
            if (!conditional)
                continue;
        } else if (IsRet(insn)) {
            continue;
        } else if ((insn & 0xFFFFFC1Fu) == 0xD61F0000u) {
            std::vector<size_t> targets;
            size_t guard = 0;
            if (!DecodeCoroutineSwitch(input, i, &targets, &guard))
                return false;
            for (size_t dest : targets)
                edge(i, dest);
            switches.push_back({guard, i});
            continue;
        } else {
            uintptr_t target = 0;
            uint32_t reg = 0;
            const bool direct_call = DecodeBlTarget(input.function_start + i * 4u, insn, &target);
            // Intra-function calls require return-edge modelling; this scanner
            // accepts only calls to other functions with a fallthrough return.
            if (direct_call && target >= input.function_start &&
                target - input.function_start < count * sizeof(uint32_t))
                return false;
            if (IsControlFlowBoundary(insn) && !direct_call && !IsBlr(insn, &reg))
                return false;
        }
        if (i + 1u < count)
            edge(i, i + 1u);
    }
    for (const auto& dispatch : switches) {
        for (size_t i = dispatch.first + 1u; i <= dispatch.second; ++i) {
            if (flow->previous[i].size() != 1u || flow->previous[i][0] != i - 1u)
                return false;
        }
    }
    return true;
}

bool Reachable(const ControlFlow& flow, size_t start, size_t target, size_t blocked) {
    std::vector<bool> seen(flow.next.size(), false);
    std::vector<size_t> pending{start};
    while (!pending.empty()) {
        const size_t at = pending.back();
        pending.pop_back();
        if (at == blocked || seen[at])
            continue;
        if (at == target)
            return true;
        seen[at] = true;
        for (size_t next : flow.next[at])
            pending.push_back(next);
    }
    return false;
}

enum class ValueKind { kUnknown, kSaveManager, kClass, kSlot };
struct RegisterValue {
    ValueKind kind = ValueKind::kUnknown;
    size_t origin = 0;
    uint32_t offset = 0;
    bool save_manager = false;
    // Identity of this value, distinct from the object whose class/slot it
    // may describe. A zero-offset field load can also yield another object.
    size_t value_id = 0;
};

// Track individual definitions across MOV aliases and the single predecessor
// path only. Calls preserve X19-X29; merges and unknown writes end the proof.
RegisterValue TraceRegister(const SavePageCallerScanInput& input, const ControlFlow& flow,
                            size_t before, uint32_t reg, size_t budget) {
    if (reg >= 31u || budget == 0u)
        return {};
    while (before > 0u && budget-- > 0u) {
        if (flow.previous[before].size() != 1u || flow.previous[before][0] != before - 1u)
            break;
        const size_t i = before - 1u;
        const uint32_t insn = input.instructions[i];
        const RegisterValue unknown{ValueKind::kUnknown, (i + 1u) * 32u + reg};
        uintptr_t target = 0;
        uint32_t fn_reg = 0;
        if (DecodeBlTarget(input.function_start + i * 4u, insn, &target) || IsBlr(insn, &fn_reg)) {
            if (reg == 0u && target == input.get_save_manager)
                return {ValueKind::kSaveManager, (i + 1u) * 32u, 0u, true};
            if (reg < 19u || reg == 30u)
                return unknown;
        } else {
            uint32_t rd = 0, rn = 0, imm = 0, rt2 = 0;
            int32_t signed_offset = 0;
            if (DecodeMovReg64(insn, &rd, &rn) && rd == reg) {
                return TraceRegister(input, flow, i, rn, budget);
            }
            if (DecodeAddImm64(insn, &rd, &rn, &imm) && rd == reg) {
                auto base = TraceRegister(input, flow, i, rn, budget);
                if (base.kind != ValueKind::kClass ||
                    imm > kMaxVtableByteOffset - base.offset)
                    return unknown;
                base.offset += imm;
                return base;
            }
            bool load = DecodeLdr64UnsignedOffset(insn, &rd, &rn, &imm) && rd == reg;
            if (!load && DecodeLdp64SignedOffset(insn, &rd, &rt2, &rn, &signed_offset) &&
                (rd == reg || rt2 == reg)) {
                if (rd == rt2 || signed_offset < 0)
                    return unknown;
                imm = static_cast<uint32_t>(signed_offset) + (rt2 == reg ? 8u : 0u);
                load = true;
            }
            if (load) {
                auto base = TraceRegister(input, flow, i, rn, budget);
                if (base.kind == ValueKind::kClass && imm <= kMaxVtableByteOffset - base.offset &&
                    base.offset + imm != 0u) {
                    base.kind = ValueKind::kSlot;
                    base.offset += imm;
                    base.value_id = unknown.origin;
                    return base;
                }
                if (imm == 0u && base.origin != 0u)
                    return {ValueKind::kClass, base.value_id ? base.value_id : base.origin,
                            0u, base.kind == ValueKind::kSaveManager, unknown.origin};
                return unknown;
            }
            int64_t branch_offset = 0;
            bool conditional = false;
            if (!DecodeBranch(insn, &branch_offset, &conditional) && InstructionClobbersGpr(insn, reg))
                return unknown;
        }
        before = i;
    }
    return {ValueKind::kUnknown, (before + 1u) * 32u + reg};
}

enum class VirtualCall { kUnresolved, kOtherSlot, kSave };
VirtualCall ClassifyVirtualCall(const SavePageCallerScanInput& input, const ControlFlow& flow,
                               size_t at, uint32_t fn_reg) {
    const auto fn = TraceRegister(input, flow, at, fn_reg, kMaxVtableBacktrackSteps);
    const auto receiver = TraceRegister(input, flow, at, 0u, kMaxVtableBacktrackSteps);
    const size_t receiver_id = receiver.value_id ? receiver.value_id : receiver.origin;
    if (fn.kind != ValueKind::kSlot || fn.origin != receiver_id)
        return VirtualCall::kUnresolved;
    const bool save_slot = fn.offset == input.vtable_method_ptr_offset;
    // Other calls in MoveNext have zero or one explicit parameter. Require the
    // matching MethodInfo load too; an arbitrary indirect call is not ignored.
    for (uint32_t info_reg = save_slot ? 2u : 1u; info_reg <= 2u; ++info_reg) {
        const auto info = TraceRegister(input, flow, at, info_reg, kMaxVtableBacktrackSteps);
        if (info.kind != ValueKind::kSlot || info.origin != fn.origin || info.offset != fn.offset + 8u)
            continue;
        if (!save_slot)
            return VirtualCall::kOtherSlot;
        if (fn.save_manager && receiver.kind == ValueKind::kSaveManager &&
            info.offset == input.vtable_method_info_offset)
            return VirtualCall::kSave;
    }
    return VirtualCall::kUnresolved;
}

} // namespace

EhFrameFunctionBounds ResolveEhFrameFunctionBounds(const EhFrameResolveInput& input) {
    EhFrameFunctionBounds out;
    if (input.eh_frame_hdr_vaddr == 0 || input.eh_frame_hdr_size < 4 ||
        !input.ranges || input.range_count == 0 ||
        input.function_start == 0 || (input.function_start & 3u) != 0 ||
        input.exec_segment_end <= input.exec_segment_start ||
        input.function_start < input.exec_segment_start ||
        input.function_start >= input.exec_segment_end) {
        out.error = "invalid eh_frame lookup input or function_start outside executable segment";
        return out;
    }

    if (input.eh_frame_hdr_vaddr >
        std::numeric_limits<uintptr_t>::max() - input.eh_frame_hdr_size) {
        out.error = "eh_frame_hdr address overflow";
        return out;
    }

    const uintptr_t hdr_start = input.eh_frame_hdr_vaddr;
    const uintptr_t hdr_end = hdr_start + input.eh_frame_hdr_size;

    uint8_t header[4] = {};
    if (!ReadMappedBytes(input.ranges, input.range_count, hdr_start, sizeof(header), header)) {
        out.error = "failed to read eh_frame_hdr header";
        return out;
    }

    const uint8_t version = header[0];
    const uint8_t eh_frame_ptr_enc = header[1];
    const uint8_t fde_count_enc = header[2];
    const uint8_t table_enc = header[3];
    if (version != 1u || fde_count_enc == kDwEhPeOmit || table_enc == kDwEhPeOmit) {
        out.error = "unsupported eh_frame_hdr version or missing binary search table";
        return out;
    }

    uintptr_t cursor = hdr_start + 4u;
    if (eh_frame_ptr_enc != kDwEhPeOmit) {
        uintptr_t eh_frame_ptr = 0;
        if (!DecodeEhPointer(
                input.ranges, input.range_count, &cursor, hdr_end,
                eh_frame_ptr_enc, hdr_start, true, &eh_frame_ptr)) {
            out.error = "failed to decode eh_frame_ptr";
            return out;
        }
    }

    uintptr_t fde_count = 0;
    if (!DecodeEhPointer(
            input.ranges, input.range_count, &cursor, hdr_end,
            fde_count_enc, hdr_start, false, &fde_count) ||
        fde_count == 0) {
        out.error = "failed to decode eh_frame_hdr fde_count";
        return out;
    }

    size_t field_size = 0;
    if (!FixedEhEncodingByteSize(table_enc, &field_size)) {
        out.error = "unsupported non-fixed eh_frame_hdr table encoding";
        return out;
    }
    const size_t entry_size = field_size * 2u;
    const size_t remaining = static_cast<size_t>(hdr_end - cursor);
    if (fde_count > remaining / entry_size) {
        out.error = "eh_frame_hdr table exceeds header size";
        return out;
    }

    const uintptr_t table_start = cursor;
    size_t lo = 0;
    size_t hi = static_cast<size_t>(fde_count);
    uintptr_t matched_fde_vaddr = 0;
    size_t matched_index = 0;
    bool found = false;

    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2u;
        uintptr_t entry_cursor = table_start + mid * entry_size;
        const uintptr_t entry_limit = entry_cursor + entry_size;
        uintptr_t init_loc = 0;
        uintptr_t fde_vaddr = 0;
        if (!DecodeEhPointer(
                input.ranges, input.range_count, &entry_cursor, entry_limit,
                table_enc, hdr_start, true, &init_loc) ||
            !DecodeEhPointer(
                input.ranges, input.range_count, &entry_cursor, entry_limit,
                table_enc, hdr_start, true, &fde_vaddr)) {
            out.error = "failed to decode eh_frame_hdr table entry";
            return out;
        }

        if (init_loc == input.function_start) {
            matched_fde_vaddr = fde_vaddr;
            matched_index = mid;
            found = true;
            break;
        }
        if (init_loc < input.function_start) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }

    if (!found || matched_fde_vaddr == 0) {
        out.error = "no exact FDE entry for function_start in eh_frame_hdr";
        return out;
    }

    uintptr_t next_function_start = input.exec_segment_end;
    for (int neighbor : {-1, 1}) {
        if ((neighbor < 0 && matched_index == 0u) ||
            (neighbor > 0 && matched_index + 1u >= fde_count))
            continue;
        const size_t index = neighbor < 0 ? matched_index - 1u : matched_index + 1u;
        uintptr_t entry_cursor = table_start + index * entry_size;
        uintptr_t start = 0;
        if (!DecodeEhPointer(input.ranges, input.range_count, &entry_cursor,
                entry_cursor + entry_size, table_enc, hdr_start, true, &start) ||
            (neighbor < 0 ? start >= input.function_start : start <= input.function_start)) {
            out.error = "duplicate or unordered neighboring FDE entry";
            return out;
        }
        if (neighbor > 0)
            next_function_start = start;
    }

    // Parse FDE header.
    uint32_t fde_length = 0;
    uint32_t cie_offset = 0;
    if (!ReadMappedValue(input.ranges, input.range_count, matched_fde_vaddr, &fde_length) ||
        fde_length < 8u || fde_length == 0xFFFFFFFFu) {
        out.error = "invalid FDE length";
        return out;
    }
    if (matched_fde_vaddr > std::numeric_limits<uintptr_t>::max() - 4u - fde_length) {
        out.error = "FDE address overflow";
        return out;
    }
    const uintptr_t fde_end = matched_fde_vaddr + 4u + fde_length;
    const uintptr_t cie_ptr_field = matched_fde_vaddr + 4u;
    if (!ReadMappedValue(input.ranges, input.range_count, cie_ptr_field, &cie_offset) ||
        cie_offset == 0u || cie_offset > cie_ptr_field) {
        out.error = "invalid FDE CIE pointer";
        return out;
    }
    const uintptr_t cie_vaddr = cie_ptr_field - cie_offset;

    // Parse CIE to extract FDE pointer encoding ('R' augmentation).
    uint32_t cie_length = 0;
    uint32_t cie_id = 0;
    if (!ReadMappedValue(input.ranges, input.range_count, cie_vaddr, &cie_length) ||
        cie_length < 8u || cie_length == 0xFFFFFFFFu) {
        out.error = "invalid CIE length";
        return out;
    }
    if (cie_vaddr > std::numeric_limits<uintptr_t>::max() - 4u - cie_length) {
        out.error = "CIE address overflow";
        return out;
    }
    const uintptr_t cie_end = cie_vaddr + 4u + cie_length;
    if (cie_end > matched_fde_vaddr) {
        out.error = "CIE overlaps target FDE";
        return out;
    }
    if (!ReadMappedValue(input.ranges, input.range_count, cie_vaddr + 4u, &cie_id) ||
        cie_id != 0u) {
        out.error = "CIE ID is not zero";
        return out;
    }

    uintptr_t cie_cursor = cie_vaddr + 8u;
    uint8_t cie_version = 0;
    if (cie_cursor >= cie_end ||
        !ReadMappedValue(input.ranges, input.range_count, cie_cursor, &cie_version)) {
        out.error = "failed to read CIE version";
        return out;
    }
    ++cie_cursor;
    if (cie_version != 1u && cie_version != 3u && cie_version != 4u) {
        out.error = "unsupported CIE version";
        return out;
    }

    std::string augmentation;
    bool aug_terminated = false;
    while (cie_cursor < cie_end) {
        uint8_t ch = 0;
        if (!ReadMappedValue(input.ranges, input.range_count, cie_cursor, &ch)) {
            out.error = "failed to read CIE augmentation";
            return out;
        }
        ++cie_cursor;
        if (ch == 0u) {
            aug_terminated = true;
            break;
        }
        if (augmentation.size() >= 32u) {
            out.error = "CIE augmentation too long";
            return out;
        }
        augmentation.push_back(static_cast<char>(ch));
    }
    if (!aug_terminated) {
        out.error = "unterminated CIE augmentation";
        return out;
    }

    if (cie_version == 4u) {
        uint8_t sizes[2] = {};
        if (cie_end - cie_cursor < 2u ||
            !ReadMappedBytes(input.ranges, input.range_count, cie_cursor, 2u, sizes) ||
            sizes[0] != 8u || sizes[1] != 0u) {
            out.error = "unsupported or truncated CIE v4 address/segment sizes";
            return out;
        }
        cie_cursor += 2u; // address_size + segment_selector_size
    }

    uint64_t code_align = 0;
    int64_t data_align = 0;
    if (!ReadUleb128(input.ranges, input.range_count, &cie_cursor, cie_end, &code_align) ||
        !ReadSleb128(input.ranges, input.range_count, &cie_cursor, cie_end, &data_align)) {
        out.error = "failed to read CIE alignment factors";
        return out;
    }

    if (cie_version == 1u) {
        if (cie_cursor >= cie_end) {
            out.error = "truncated CIE v1 return register";
            return out;
        }
        ++cie_cursor;
    } else {
        uint64_t ret_reg = 0;
        if (!ReadUleb128(input.ranges, input.range_count, &cie_cursor, cie_end, &ret_reg)) {
            out.error = "failed to read CIE return register";
            return out;
        }
    }

    uint8_t fde_ptr_encoding = kDwEhPeAbsptr;
    if (!augmentation.empty()) {
        if (augmentation[0] != 'z') {
            out.error = "unsupported CIE augmentation without 'z'";
            return out;
        }
        uint64_t aug_len = 0;
        if (!ReadUleb128(input.ranges, input.range_count, &cie_cursor, cie_end, &aug_len) ||
            aug_len > cie_end - cie_cursor) {
            out.error = "invalid CIE augmentation length";
            return out;
        }
        const uintptr_t aug_end = cie_cursor + static_cast<uintptr_t>(aug_len);
        for (size_t i = 1; i < augmentation.size(); ++i) {
            const char c = augmentation[i];
            if (c == 'L') {
                if (cie_cursor >= aug_end) {
                    out.error = "truncated 'L' augmentation";
                    return out;
                }
                ++cie_cursor;
            } else if (c == 'P') {
                uint8_t p_enc = 0;
                if (cie_cursor >= aug_end ||
                    !ReadMappedValue(input.ranges, input.range_count, cie_cursor, &p_enc)) {
                    out.error = "truncated 'P' augmentation";
                    return out;
                }
                ++cie_cursor;
                uintptr_t personality = 0;
                // Only consume the encoded P item. Its target is not used to
                // establish function bounds, so do not dereference personality
                // slots (which may live in a writable PT_LOAD).
                if (!DecodeEhPointer(
                        input.ranges, input.range_count, &cie_cursor, aug_end,
                        static_cast<uint8_t>(p_enc & ~kDwEhPeIndirect), 0u, true, &personality)) {
                    out.error = "failed to skip 'P' personality pointer";
                    return out;
                }
            } else if (c == 'R') {
                if (cie_cursor >= aug_end ||
                    !ReadMappedValue(input.ranges, input.range_count, cie_cursor, &fde_ptr_encoding)) {
                    out.error = "truncated 'R' augmentation";
                    return out;
                }
                ++cie_cursor;
            } else if (c == 'S' || c == 'B') {
                // Flag-only augmentation characters (signal frame / B-key).
            } else {
                out.error = "unknown CIE augmentation character";
                return out;
            }
        }
    }

    // Decode FDE pc_begin and pc_range.
    uintptr_t fde_cursor = matched_fde_vaddr + 8u;
    uintptr_t pc_begin = 0;
    uintptr_t pc_range = 0;
    if (!DecodeEhPointer(
            input.ranges, input.range_count, &fde_cursor, fde_end,
            fde_ptr_encoding, 0u, true, &pc_begin) ||
        !DecodeEhPointer(
            input.ranges, input.range_count, &fde_cursor, fde_end,
            static_cast<uint8_t>(fde_ptr_encoding & 0x0Fu), 0u, false, &pc_range)) {
        out.error = "failed to decode FDE pc_begin/pc_range";
        return out;
    }

    if (!augmentation.empty()) {
        uint64_t aug_len = 0;
        if (!ReadUleb128(input.ranges, input.range_count, &fde_cursor, fde_end, &aug_len) ||
            aug_len > fde_end - fde_cursor) {
            out.error = "truncated FDE augmentation";
            return out;
        }
        fde_cursor += static_cast<uintptr_t>(aug_len);
    }

    if (pc_begin != input.function_start || pc_range == 0u || (pc_range & 3u) != 0u) {
        out.error = "FDE pc_begin/pc_range mismatch or unaligned";
        return out;
    }
    if (pc_begin > std::numeric_limits<uintptr_t>::max() - pc_range) {
        out.error = "FDE range overflow";
        return out;
    }
    const uintptr_t pc_end = pc_begin + pc_range;
    if (pc_end > input.exec_segment_end || pc_end > next_function_start) {
        out.error = "FDE end exceeds executable segment or overlaps next function";
        return out;
    }

    out.ok = true;
    out.start = pc_begin;
    out.end = pc_end;
    return out;
}

SavePageCallerScanResult ScanSavePageCaller(const SavePageCallerScanInput& input) {
    SavePageCallerScanResult out;

    // 1. Validate inputs and trusted bounds (fail-closed).
    if (!input.instructions || input.instruction_count < 4u ||
        input.instruction_count > kMaxTrustedInstructions) {
        out.error = "invalid or untrusted CoStartPage.MoveNext instruction range";
        return out;
    }
    if (input.function_start == 0 || (input.function_start & 3u) != 0u) {
        out.error = "invalid CoStartPage.MoveNext function_start";
        return out;
    }
    const size_t byte_len = input.instruction_count * sizeof(uint32_t);
    if (input.function_start > std::numeric_limits<uintptr_t>::max() - byte_len) {
        out.error = "CoStartPage.MoveNext address range overflow";
        return out;
    }
    if (input.enable_save_on_page_top == 0 || (input.enable_save_on_page_top & 3u) != 0u ||
        input.check_system_data_write == 0 || (input.check_system_data_write & 3u) != 0u ||
        input.update_auto_save_data == 0 || (input.update_auto_save_data & 3u) != 0u ||
        input.command_is_load_end == 0 || (input.command_is_load_end & 3u) != 0u ||
        input.get_save_manager == 0 || (input.get_save_manager & 3u) != 0u) {
        out.error = "missing or unaligned anchor/target method address";
        return out;
    }
    if (input.enable_save_on_page_top == input.check_system_data_write ||
        input.enable_save_on_page_top == input.update_auto_save_data ||
        input.check_system_data_write == input.update_auto_save_data ||
        input.enable_save_on_page_top == input.command_is_load_end ||
        input.check_system_data_write == input.command_is_load_end ||
        input.update_auto_save_data == input.command_is_load_end ||
        input.get_save_manager == input.enable_save_on_page_top ||
        input.get_save_manager == input.check_system_data_write ||
        input.get_save_manager == input.update_auto_save_data ||
        input.get_save_manager == input.command_is_load_end) {
        out.error = "duplicate anchor/target method addresses";
        return out;
    }
    if (input.vtable_method_ptr_offset < 8u ||
            input.vtable_method_ptr_offset > kMaxVtableByteOffset - 8u ||
            (input.vtable_method_ptr_offset & 7u) != 0u ||
            input.vtable_method_info_offset != input.vtable_method_ptr_offset + 8u ||
            input.vtable_method_info_offset > kMaxVtableByteOffset) {
            out.error = "invalid AdvSaveManager vtable offset";
            return out;
    }

    ControlFlow flow;
    if (!BuildControlFlow(input, &flow)) {
        out.error = "unresolved or unbounded CoStartPage.MoveNext control flow";
        return out;
    }

    // 2. Scan the entire trusted function body for anchors, command-loop barrier,
    //    and all UpdateAutoSaveData call sites.
    std::vector<size_t> enable_indices;
    std::vector<size_t> check_write_indices;
    std::vector<size_t> cmd_loop_indices;

    struct CallMatch {
        size_t index = 0;
        SavePageCallKind kind = SavePageCallKind::kNone;
    };
    std::vector<CallMatch> matches;
    size_t unresolved_call = input.instruction_count;

    for (size_t i = 0; i < input.instruction_count; ++i) {
        const uint32_t insn = input.instructions[i];
        const uintptr_t pc = input.function_start + i * sizeof(uint32_t);

        uintptr_t bl_target = 0;
        if (DecodeBlTarget(pc, insn, &bl_target)) {
            if (bl_target == input.enable_save_on_page_top)
                enable_indices.push_back(i);
            if (bl_target == input.check_system_data_write)
                check_write_indices.push_back(i);
            if (bl_target == input.command_is_load_end)
                cmd_loop_indices.push_back(i);
            if (bl_target == input.update_auto_save_data)
                matches.push_back({i, SavePageCallKind::kDirectBl});
            continue;
        }

        uint32_t blr_reg = 0;
        if (IsBlr(insn, &blr_reg)) {
            const auto kind = ClassifyVirtualCall(input, flow, i, blr_reg);
            if (kind == VirtualCall::kSave) {
                matches.push_back({i, SavePageCallKind::kVirtualVtableBlr});
            }
            if (kind == VirtualCall::kUnresolved && unresolved_call == input.instruction_count)
                unresolved_call = i;
        }
    }

    out.match_count = matches.size();
    if (unresolved_call != input.instruction_count) {
        out.error = "unresolved indirect call or AdvSaveManager receiver at function byte offset " +
            std::to_string(unresolved_call * 4u) + "; uniqueness unproven";
        return out;
    }

    // 3. Enforce anchor uniqueness, strict ordering, and pre-command placement.
    if (enable_indices.size() != 1u) {
        out.error = enable_indices.empty()
            ? "missing BL AdvScenarioThread.EnableSaveOnPageTop anchor"
            : "ambiguous BL AdvScenarioThread.EnableSaveOnPageTop anchor";
        return out;
    }
    if (check_write_indices.size() != 1u) {
        out.error = check_write_indices.empty()
            ? "missing BL AdvScenarioThread.CheckSystemDataWriteIfChanged anchor"
            : "ambiguous BL AdvScenarioThread.CheckSystemDataWriteIfChanged anchor";
        return out;
    }
    if (cmd_loop_indices.empty()) {
        out.error = "missing BL AdvCommand.IsLoadEnd pre-command barrier";
        return out;
    }

    const size_t enable_idx = enable_indices[0];
    const size_t check_idx = check_write_indices[0];
    const size_t first_cmd_loop_idx = cmd_loop_indices[0];

    if (enable_idx >= check_idx) {
        out.error = "EnableSaveOnPageTop does not precede CheckSystemDataWriteIfChanged";
        return out;
    }
    if (check_idx >= first_cmd_loop_idx) {
        out.error = "page-top save window does not precede command loop";
        return out;
    }
    for (size_t i = enable_idx + 1u; i < check_idx; ++i) {
        if (IsRet(input.instructions[i])) {
            out.error = "unexpected RET inside page-top save window";
            return out;
        }
    }

    // 4. Enforce global uniqueness inside the function body and strict window
    //    membership.
    if (matches.empty()) {
        out.error = "no AdvSaveManager.UpdateAutoSaveData call found in CoStartPage.MoveNext";
        return out;
    }
    if (matches.size() > 1u) {
        out.error = "multiple AdvSaveManager.UpdateAutoSaveData calls found in CoStartPage.MoveNext";
        return out;
    }

    const CallMatch& match = matches[0];
    if (match.index <= enable_idx || match.index >= check_idx) {
        out.error = "UpdateAutoSaveData call is outside pre-command page-top anchor window";
        return out;
    }
    if (match.index + 1u >= input.instruction_count) {
        out.error = "SavePageCaller return address falls outside trusted function bounds";
        return out;
    }

    // Prove membership by edges, not instruction addresses. No external or
    // backward edge may enter the anchor window, and no command-loop path
    // may return to it. A skipped save path is legal; a dead candidate is not.
    for (size_t i = enable_idx + 1u; i <= check_idx; ++i) {
        for (size_t previous : flow.previous[i]) {
            if (previous < enable_idx || previous >= i) {
                out.error = "alternate or backward entry into page-top save window";
                return out;
            }
        }
    }
    if (!Reachable(flow, 0u, match.index, input.instruction_count) ||
        Reachable(flow, 0u, match.index, enable_idx) ||
        !Reachable(flow, enable_idx, match.index, check_idx)) {
        out.error = "save call is not exclusively reachable through page-top anchor";
        return out;
    }
    for (size_t cmd : cmd_loop_indices) {
        if (Reachable(flow, cmd, match.index, input.instruction_count)) {
            out.error = "command-loop path reaches page-top save call";
            return out;
        }
    }
    for (size_t i = match.index; i < check_idx; ++i) {
        if (flow.next[i].size() != 1u || flow.next[i][0] != i + 1u) {
            out.error = "save call does not lead directly to CheckSystemDataWriteIfChanged";
            return out;
        }
    }

    out.ok = true;
    out.call_address = input.function_start + match.index * sizeof(uint32_t);
    out.save_page_caller = input.function_start + (match.index + 1u) * sizeof(uint32_t);
    out.call_kind = match.kind;
    return out;
}

} // namespace het::runtime
