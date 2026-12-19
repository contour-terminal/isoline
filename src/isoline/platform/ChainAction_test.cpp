// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <utility>

#include <isoline/platform/ChainAction.hpp>
#include <isoline/platform/FaultContext.hpp>

using isoline::platform::ChainAction;
using isoline::platform::chainActionFor;
using isoline::platform::ChainActionTable;
using isoline::platform::FaultOrigin;
using isoline::platform::PreviousDisposition;

TEST_CASE("ChainAction.chainActionTable")
{
    // Every (disposition, origin) has its row. A handler is called whoever raised the fault; SIG_DFL dies of
    // the fault by raising it again, a kernel one too (it may have been sent with a fault's code); SIG_IGN
    // dies of a kernel fault the same way, since a synchronous fault cannot be ignored, and leaves a sent one
    // ignored.
    STATIC_CHECK(ChainActionTable.size() == 8);
    struct Expected
    {
        PreviousDisposition previous;
        FaultOrigin origin;
        ChainAction action;
    };
    for (auto const& row:
         { Expected {
               PreviousDisposition::Default, FaultOrigin::Kernel, ChainAction::RestoreDefaultAndReraise },
           Expected {
               PreviousDisposition::Default, FaultOrigin::Sent, ChainAction::RestoreDefaultAndReraise },
           Expected {
               PreviousDisposition::Ignore, FaultOrigin::Kernel, ChainAction::RestoreDefaultAndReraise },
           Expected { PreviousDisposition::Ignore, FaultOrigin::Sent, ChainAction::ReturnIgnored },
           Expected { PreviousDisposition::PlainHandler, FaultOrigin::Kernel, ChainAction::CallPlainHandler },
           Expected { PreviousDisposition::PlainHandler, FaultOrigin::Sent, ChainAction::CallPlainHandler },
           Expected {
               PreviousDisposition::SigInfoHandler, FaultOrigin::Kernel, ChainAction::CallSigInfoHandler },
           Expected {
               PreviousDisposition::SigInfoHandler, FaultOrigin::Sent, ChainAction::CallSigInfoHandler } })
    {
        INFO("disposition " << static_cast<int>(row.previous) << ", origin " << static_cast<int>(row.origin));
        CHECK(chainActionFor(row.previous, row.origin) == row.action);
    }
}
