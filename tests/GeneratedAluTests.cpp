#include "src/core/generated_808X/GeneratedCpu.h"
#include <array>
#include <cstdio>
#include <cstdlib>

using Intel = marty::intel::GeneratedCpu;
namespace marty::intel {
struct AluTestAccess {
    static void commitFlags(GeneratedCpu& c) { c.updateFlags(); c.finishEuWriteback(); }
    static void seed(GeneratedCpu& c, unsigned f) {
        c.carry_ = f & 1;
        c.overflow_ = f & 2;
        c.sign_ = f & 4;
        c.zero_ = f & 8;
        c.auxiliary_ = f & 16;
        c.parity_ = f & 32 ? 4 : 0;
    }
    static auto state(const GeneratedCpu& c) {
        return std::array<unsigned, 7>{c.carry_, c.overflow_, c.sign_, c.zero_,
            c.auxiliary_, c.parity_, c.registers_[15]};
    }
};
}
using Access = marty::intel::AluTestAccess;
static unsigned cases = 0;
static uint32_t randomState = 0x83ab12e5;
static uint32_t nextRandom() {
    randomState ^= randomState << 13;
    randomState ^= randomState >> 17;
    randomState ^= randomState << 5;
    return randomState;
}

template<Intel::AluOp Op, Intel::AluInput Input>
static void check() {
    constexpr std::array<uint16_t, 14> limits{0, 1, 7, 8, 15, 16, 0x7f, 0x80, 0xfe, 0xff, 0x100, 0x7fff, 0x8000, 0xffff};
    for (auto model : {Intel::Model::Intel8088, Intel::Model::Intel8086}) {
        for (bool word : {false, true}) {
            for (unsigned n = 0; n < 16384; ++n) {
                Intel reference(model);
                reference.alu_ = Op;
                reference.alu_input_ = Input;
                reference.word_size_ = word;
                reference.carry_latch_ = (n & 64) != 0;
                reference.group_ = n & 128 ? Intel::groupIncDec : 0;
                reference.super_zero_ = (n & 256) != 0;
                reference.flags() = uint16_t(nextRandom());
                for (unsigned r = 12; r <= 14; ++r) {
                    reference.registers_[r] = uint16_t(nextRandom());
                }
                if (n < limits.size() * limits.size()) {
                    reference.tmpb() = limits[n / limits.size()];
                    reference.registers_[12 + unsigned(Input)] = limits[n % limits.size()];
                }
                Access::seed(reference, n & 63);
                Intel candidate = reference;
                const auto expected = reference.doALU();
                const auto actual = candidate.doALUFixed<Op, Input>();

                if (expected != actual || Access::state(reference) != Access::state(candidate)) {
                    std::fprintf(stderr, "ALU mismatch op=%u input=%u model=%u word=%u sample=%u\n",
                        unsigned(Op), unsigned(Input), unsigned(model), unsigned(word), n);
                    std::exit(1);
                }
                Access::commitFlags(reference);
                Access::commitFlags(candidate);
                if (Access::state(reference) != Access::state(candidate)) {
                    std::exit(2);
                }
                ++cases;
            }
        }
    }
}

int main() {
#define CHECK_ALU(op, input) check<Intel::AluOp::op, Intel::AluInput::input>()
#include "fixtures/GeneratedAluPairs.inc"
#undef CHECK_ALU
    std::printf("Passed %u specialized ALU result/internal flag/architectural flag cases, both models and widths.\n", cases);
}
