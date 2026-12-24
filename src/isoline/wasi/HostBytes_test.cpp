// SPDX-License-Identifier: Apache-2.0
// The host bytes a store's wasi:http objects hold (P14b D6): a budget with a cap, and the charges against it.
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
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
    CHECK(other.bytes() == 0);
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
