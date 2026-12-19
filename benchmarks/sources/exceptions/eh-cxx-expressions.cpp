// SPDX-License-Identifier: Apache-2.0
//
// eh-cxx-expressions: C++ exceptions as a compiler emits them for Wasm's exnref form (-fwasm-exceptions,
// legacy exceptions off), run through libc++abi and libunwind. A recursive-descent evaluator reads a corpus
// of 256 generated arithmetic expressions; about 3 in 10 are faulty (a division by zero, an unclosed
// parenthesis, a stray character, nesting too deep) and throw an exception of a class of its own, derived
// from one base with a virtual what(). The throws pass RAII guards, whose destructors run as the stack
// unwinds; a parenthesized subexpression catches its error by reference, adds its depth and rethrows it
// with `throw;`; and the top level catches by the base class, with a catch (...) behind it. Every
// iteration evaluates the corpus with another variable binding.
//
// Built by benchmarks/build-guests.sh, freestanding but for libc++abi, libunwind and libc.a's allocator
// (benchmarks/shim/cxx-runtime.c says why).
#include <stddef.h>
#include <stdint.h>

extern "C"
{
#include "benchmark.h"
}

namespace
{

/// The corpus: kExpressions expressions of up to kLength characters each, NUL-terminated.
constexpr auto kExpressions = 256;
constexpr auto kLength = 64;
/// The deepest nesting the evaluator accepts.
constexpr auto kMaximumDepth = 5;

char corpus[kExpressions][kLength];

/// The base of every evaluation error.
class EvaluationError
{
  public:
    explicit EvaluationError(int position): _position { position } {}
    virtual ~EvaluationError() = default;
    virtual char const* what() const noexcept = 0;
    int position() const noexcept { return _position; }
    void addDepth(int depth) noexcept { _depth += depth; }
    int depth() const noexcept { return _depth; }

  private:
    int _position;
    int _depth = 0;
};

class DivisionByZero final: public EvaluationError
{
  public:
    using EvaluationError::EvaluationError;
    char const* what() const noexcept override { return "division by zero"; }
};

class UnexpectedCharacter final: public EvaluationError
{
  public:
    UnexpectedCharacter(int position, char found): EvaluationError { position }, _found { found } {}
    char const* what() const noexcept override { return "unexpected character"; }
    char found() const noexcept { return _found; }

  private:
    char _found;
};

class TooDeep final: public EvaluationError
{
  public:
    using EvaluationError::EvaluationError;
    char const* what() const noexcept override { return "nesting too deep"; }
};

/// Counts the frames it guards: its destructor runs on the way out, normal or unwinding.
class DepthGuard
{
  public:
    DepthGuard(int& depth, int& unwound): _depth { depth }, _unwound { unwound }
    {
        if (++_depth > kMaximumDepth)
            throw TooDeep { _depth };
    }
    ~DepthGuard()
    {
        --_depth;
        ++_unwound;
    }
    DepthGuard(DepthGuard const&) = delete;
    DepthGuard& operator=(DepthGuard const&) = delete;

  private:
    int& _depth;
    int& _unwound;
};

/// expression := term (('+' | '-') term)*; term := factor (('*' | '/') factor)*;
/// factor := digit+ | 'x' | '(' expression ')'. Unsigned, so that an overflow wraps rather than being
/// undefined.
class Evaluator
{
  public:
    Evaluator(char const* text, uint64_t x): _text { text }, _x { x } {}

    uint64_t evaluate()
    {
        auto const value = expression();
        if (_text[_position] != '\0')
            throw UnexpectedCharacter { _position, _text[_position] };
        return value;
    }

    int unwound() const noexcept { return _unwound; }

  private:
    uint64_t expression()
    {
        auto const guard = DepthGuard { _depth, _unwound };
        auto value = term();
        while (_text[_position] == '+' || _text[_position] == '-')
        {
            auto const op = _text[_position++];
            auto const rhs = term();
            value = op == '+' ? value + rhs : value - rhs;
        }
        return value;
    }

    uint64_t term()
    {
        auto value = factor();
        while (_text[_position] == '*' || _text[_position] == '/')
        {
            auto const op = _text[_position++];
            auto const at = _position;
            auto const rhs = factor();
            if (op == '*')
                value *= rhs;
            else if (rhs == 0)
                throw DivisionByZero { at };
            else
                value /= rhs;
        }
        return value;
    }

    uint64_t factor()
    {
        auto const c = _text[_position];
        if (c == 'x')
        {
            ++_position;
            return _x;
        }
        if (c == '(')
        {
            ++_position;
            try
            {
                auto const value = expression();
                if (_text[_position] != ')')
                    throw UnexpectedCharacter { _position, _text[_position] };
                ++_position;
                return value;
            }
            catch (EvaluationError& error)
            {
                error.addDepth(_depth);
                throw;
            }
        }
        if (c < '0' || c > '9')
            throw UnexpectedCharacter { _position, c };
        auto value = uint64_t { 0 };
        while (_text[_position] >= '0' && _text[_position] <= '9')
            value = value * 10 + (_text[_position++] - '0');
        return value;
    }

    char const* _text;
    uint64_t _x;
    int _position = 0;
    int _depth = 0;
    int _unwound = 0;
};

/// A xorshift32 generator.
class Random
{
  public:
    explicit Random(uint32_t seed): _state { seed } {}
    uint32_t next()
    {
        _state ^= _state << 13;
        _state ^= _state >> 17;
        _state ^= _state << 5;
        return _state;
    }

  private:
    uint32_t _state;
};

/// Writes a random expression of nesting @p depth at most into @p out, from @p at; returns the new end.
int generate(Random& random, char* out, int at, int depth)
{
    auto const operand = [&] {
        auto const kind = random.next() % 8;
        if (kind <= 1 && depth > 0 && at < kLength - 24)
        {
            out[at++] = '(';
            at = generate(random, out, at, depth - 1);
            // One unclosed parenthesis in 16.
            if (random.next() % 16 != 0)
                out[at++] = ')';
        }
        else if (kind == 2)
            out[at++] = 'x';
        else if (kind == 3)
            out[at++] = '0'; // a likely divisor of zero
        else
        {
            out[at++] = static_cast<char>('1' + random.next() % 9);
            if (random.next() % 2 == 0)
                out[at++] = static_cast<char>('0' + random.next() % 10);
        }
    };
    operand();
    auto const operators = random.next() % 4;
    for (auto i = 0u; i < operators && at < kLength - 24; ++i)
    {
        // A stray character in place of an operator, one time in 24.
        out[at++] = random.next() % 24 == 0 ? '?' : "+-*/"[random.next() % 4];
        operand();
    }
    return at;
}

void generateCorpus()
{
    auto random = Random { 0x6d2b79f5U };
    for (auto& expression: corpus)
    {
        // Nesting up to 16: past kMaximumDepth, it throws TooDeep.
        auto const end = generate(random, expression, 0, static_cast<int>(random.next() % 17));
        expression[end] = '\0';
    }
}

} // namespace

extern "C" BENCHMARK_EXPORT int64_t run(int32_t iterations)
{
    generateCorpus();
    auto checksum = BENCHMARK_CHECKSUM_SEED;
    for (auto iteration = int32_t { 0 }; iteration < iterations; ++iteration)
    {
        for (auto const& expression: corpus)
        {
            auto evaluator = Evaluator { expression, static_cast<uint64_t>(iteration) + 1 };
            try
            {
                checksum = benchmark_mix(checksum, evaluator.evaluate());
            }
            catch (UnexpectedCharacter const& error)
            {
                checksum = benchmark_mix(checksum, static_cast<uint64_t>(error.found()) << 32U);
                checksum = benchmark_mix(checksum, static_cast<uint64_t>(error.position() + error.depth()));
            }
            catch (EvaluationError const& error)
            {
                checksum = benchmark_mix(checksum, static_cast<uint64_t>(error.what()[0]) << 40U);
                checksum = benchmark_mix(checksum, static_cast<uint64_t>(error.position() + error.depth()));
            }
            catch (...)
            {
                benchmark_trap();
            }
            checksum = benchmark_mix(checksum, static_cast<uint64_t>(evaluator.unwound()));
        }
    }
    return static_cast<int64_t>(checksum);
}
