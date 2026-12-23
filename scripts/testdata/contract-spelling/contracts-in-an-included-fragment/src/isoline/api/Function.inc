// What a source file includes is held to a source file's rules.
void FUNCTION_NAME(int const* pointer)
{
    Require(pointer != nullptr);
    contract_assert(pointer != nullptr);
    auto const check = [&]() noexcept { ISOLINE_INVARIANT(pointer != nullptr); };
    check();
}
void declared(int count) noexcept ISOLINE_PRE(count > 0);
