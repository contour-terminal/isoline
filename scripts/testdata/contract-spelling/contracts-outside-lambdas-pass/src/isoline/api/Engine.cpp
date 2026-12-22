namespace isoline::api
{
// A plain function's check, in a nested block and a loop over a structured binding.
[[nodiscard]] int checked(int* values, std::map<int, int> const& table) noexcept
{
    ISOLINE_PRECONDITION(values != nullptr);
    {
        ISOLINE_INVARIANT(values[0] >= 0);
    }
    for (auto const& [key, value]: table)
    {
        ISOLINE_INVARIANT(key <= value);
    }
    // A subscript before a block is no lambda: values[1] { … } cannot be one.
    int copy[2] { values[0], values[1] };
    if (values[1])
    {
        ISOLINE_INVARIANT(copy[1] != 0);
    }
    // The check before and after a lambda, and a lambda without one.
    ISOLINE_INVARIANT(copy[0] >= 0);
    auto const twice = [&](int value) noexcept { return value * 2; };
    ISOLINE_INVARIANT(twice(copy[0]) >= 0);
    // In a comment: [&] { ISOLINE_INVARIANT(false); }
    /* [&] { ISOLINE_PRECONDITION(false); } */
    auto const text = "[&] { ISOLINE_INVARIANT(false); }";
    auto const quoted = [] noexcept { return "ISOLINE_PRECONDITION(false)"; };
    return copy[0] + static_cast<int>(sizeof(text)) + static_cast<int>(sizeof(quoted()));
}
} // namespace isoline::api
