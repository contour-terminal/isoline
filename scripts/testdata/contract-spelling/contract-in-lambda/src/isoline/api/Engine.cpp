namespace isoline::api
{
class Engine
{
    int _count = 0;

public:
    int run(int limit) noexcept
    {
        // A lambda's body, captured `this` and all: GCC 16.2 checks the closure object instead.
        auto const check = [this]() noexcept {
            ISOLINE_INVARIANT(_count >= 0);
        };
        check();
        // Its parameters, specifiers and trailing return type before the body.
        auto const bounded = [&](int value) mutable noexcept(true) -> std::pair<int, decltype(value > 1)> {
            ISOLINE_PRECONDITION(value < limit);
            return { value, true };
        };
        // A generic lambda's template parameters and requires clause.
        auto const generic = []<typename T>
            requires Small<T> && (sizeof(T) < 8)
        (T value) noexcept {
            ISOLINE_INVARIANT(value != T {});
        };
        // A lambda inside a lambda, and one a return statement makes.
        auto const outer = [&] noexcept {
            auto const inner = [=] noexcept {
                ISOLINE_INVARIANT(limit > 0);
            };
            if (limit > 1)
            {
                ISOLINE_INVARIANT(limit > 1);
            }
            return [limit] noexcept { ISOLINE_PRECONDITION(limit > 2); };
        };
        return bounded(limit - 1).first;
    }
};
} // namespace isoline::api
