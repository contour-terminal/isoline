// SPDX-License-Identifier: Apache-2.0
// The host bytes a store's wasi:http objects hold (P14b D6): a budget with a cap, and the charges against it.
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <limits>
#include <memory>
#include <utility>

#include <isoline/wasi/HostBytes.hpp>

using isoline::wasi::BudgetAnswer;
using isoline::wasi::HostByteBudget;
using isoline::wasi::HostBytesCharge;

TEST_CASE("HostBytes.chargesHeldToTheCap")
{
    auto const budget = std::make_shared<HostByteBudget>(100);
    CHECK(budget->cap() == 100);
    auto charge = HostBytesCharge { budget };
    CHECK(charge.resize(60) == BudgetAnswer::Taken);
    CHECK(charge.bytes() == 60);
    CHECK(budget->held() == 60);
    auto other = HostBytesCharge { budget };
    CHECK(other.resize(50) == BudgetAnswer::Refused);
    CHECK(other.resize(std::numeric_limits<std::size_t>::max()) == BudgetAnswer::Refused);
    CHECK(other.bytes() == 0);
    CHECK(budget->held() == 60);
    CHECK(charge.resize(20) == BudgetAnswer::Taken);
    CHECK(budget->held() == 20);
    // A charge moved keeps its bytes; one assigned over gives its own back.
    auto moved = std::move(charge);
    CHECK(moved.bytes() == 20);
    CHECK(other.resize(30) == BudgetAnswer::Taken);
    moved = std::move(other);
    CHECK(moved.bytes() == 30);
    CHECK(budget->held() == 30);
    // Without a budget, a charge counts nothing.
    auto free = HostBytesCharge {};
    CHECK(free.resize(1000) == BudgetAnswer::Taken);
    CHECK(free.budget() == nullptr);
}

// What half the cap has left is taken where less than everything will do; the other half is resize()'s.
TEST_CASE("HostBytes.growsInTheLowerHalf")
{
    auto const budget = std::make_shared<HostByteBudget>(200);
    auto first = HostBytesCharge { budget };
    CHECK(first.growInLowerHalf(60) == 60);
    auto second = HostBytesCharge { budget };
    CHECK(second.growInLowerHalf(60) == 40);
    CHECK(second.bytes() == 40);
    CHECK(second.growInLowerHalf(1) == 0);
    CHECK(budget->held() == 100);
    auto whole = HostBytesCharge { budget };
    CHECK(whole.resize(100) == BudgetAnswer::Taken);
    CHECK(second.growInLowerHalf(1) == 0);
    CHECK(whole.resize(0) == BudgetAnswer::Taken);
    first.clear();
    CHECK(first.bytes() == 0);
    CHECK(budget->held() == 40);
    // Cleared, it still counts against its budget.
    CHECK(first.growInLowerHalf(100) == 60);
    CHECK(HostBytesCharge {}.growInLowerHalf(1'000) == 1'000);
}
