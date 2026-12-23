// SPDX-License-Identifier: Apache-2.0
//
// The installed JSON library, isoline::json, used through its headers (mode include-json of
// ConsumerModes.cmake): the consumer asks find_package() for component json alone, which needs no other of
// Isoline's. Reads a text, changes the value and writes it. Exits 0 if and only if each step gave what it
// should; otherwise it names the check that failed.

#include <cstdio>

#include <isoline/json/Reader.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/json/Writer.hpp>

namespace
{

/// Reports the failed @p check on stderr.
/// @param check The check, as the source spells it.
/// @return The exit status of a failed run.
int fail(char const* check)
{
    std::fputs("json-consumer: check failed: ", stderr);
    std::fputs(check, stderr);
    std::fputs("\n", stderr);
    return 1;
}

} // namespace

int main()
{
    auto value = isoline::json::read(R"({ "add": [2, 3] })");
    if (!value.has_value())
        return fail("read(...).has_value()");
    auto* const object = value->asObject();
    if (object == nullptr)
        return fail("value->asObject() != nullptr");
    object->set("sum", 5);
    if (isoline::json::write(*value) != R"({"add":[2,3],"sum":5})")
        return fail("write(*value)");
    return 0;
}
