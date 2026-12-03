#include <rstd/test/gtest.hpp>

import rstd;
import wescene.core;

using namespace rstd::prelude;
using owe::Random;

TEST(Random, ReseedingRepeatsMixedSamples) {
    Random::seed(u64(42));
    const auto real32  = Random::get(-2.0f, 2.0f);
    const auto real64  = Random::get(-3.0, 3.0);
    const auto integer = Random::get(u32(2), u32(100));
    const auto index   = Random::get(usize(1), usize(21));

    auto expect_samples = [&](u64 seed) {
        Random::seed(seed);
        EXPECT_EQ(Random::get(-2.0f, 2.0f), real32);
        EXPECT_EQ(Random::get(-3.0, 3.0), real64);
        EXPECT_EQ(Random::get(u32(2), u32(100)), integer);
        EXPECT_EQ(Random::get(usize(1), usize(21)), index);
    };
    expect_samples(u64(42));
    expect_samples(u64(0x10000002aULL));
}

TEST(Random, SamplesReversedAndEqualBounds) {
    Random::seed(u64(17));
    EXPECT_EQ(Random::get(2.0f, 2.0f), 2.0f);
    EXPECT_EQ(Random::get(3.0, 3.0), 3.0);
    EXPECT_EQ(Random::get(u32(4), u32(4)), u32(4));
    EXPECT_EQ(Random::get(usize(5), usize(5)), usize(5));

    bool saw_integer_low  = false;
    bool saw_integer_high = false;
    bool saw_index_low    = false;
    bool saw_index_high   = false;
    for (int i = 0; i < 32; ++i) {
        const auto real32  = Random::get(2.0f, -2.0f);
        const auto real64  = Random::get(3.0, -3.0);
        const auto integer = Random::get(u32(9), u32(8));
        const auto index   = Random::get(usize(21), usize(20));
        EXPECT_TRUE(real32 >= -2.0f && real32 < 2.0f);
        EXPECT_TRUE(real64 >= -3.0 && real64 < 3.0);
        EXPECT_TRUE(integer == u32(8) || integer == u32(9));
        EXPECT_TRUE(index == usize(20) || index == usize(21));
        saw_integer_low |= integer == u32(8);
        saw_integer_high |= integer == u32(9);
        saw_index_low |= index == usize(20);
        saw_index_high |= index == usize(21);
    }
    EXPECT_TRUE(saw_integer_low && saw_integer_high);
    EXPECT_TRUE(saw_index_low && saw_index_high);
}

TEST(Random, AdjacentRealBoundsExcludeUpperEndpoint) {
    Random::seed(u64(51));
    const auto hi32 = f32(1.0f).next_up().to_primitive();
    const auto hi64 = f64(2.0).next_up().to_primitive();
    for (int i = 0; i < 32; ++i) {
        EXPECT_EQ(Random::get(1.0f, hi32), 1.0f);
        EXPECT_EQ(Random::get(2.0, hi64), 2.0);
    }
}
