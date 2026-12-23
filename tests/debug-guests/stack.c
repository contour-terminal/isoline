/* SPDX-License-Identifier: Apache-2.0
 *
 * A debug guest (guests.txt): what the call stack of a paused guest has to get right. A recursion, whose
 * frames have the same variables with other values each, a call through a pointer, for which a test puts a
 * host function that calls the guest back, a memory that grows, a trap and a throw. The comments `stop:`,
 * `shows:` and `returns:` are read by tests: guests.txt says what they mean.
 */

/* The tag of C++'s exceptions, which the SDK has in its libraries. */
__asm__(".tagtype __cpp_exception i32\n"
        ".globl __cpp_exception\n"
        "__cpp_exception:\n");

int volatile source = 3;

/* Each frame has a value of its own in every variable, which no comment can say. */
int nested(int depth)
{
    int own = depth * 10 + 100;
    int below = 0;
    if (depth > 0)
        below = nested(depth - 1); // stop: nested-call
    return own + below;            // stop: nested
}

int inTheGuest(int value)
{
    // shows: value = 5
    return value + 1; // stop: in-the-guest
}

// shows: operation = &inTheGuest
int (*operation)(int) = &inTheGuest;

/* What the host calls back. */
__attribute__((export_name("calledBack"))) int calledBack(int value)
{
    // shows: twice = 10
    int twice = value * 2;
    return twice; // stop: called-back
}

/* Calls through the pointer: the guest itself, or the host. */
__attribute__((export_name("callsOut"))) int callsOut(int value)
{
    // shows: before = 105
    int before = value + 100;
    int result = operation(value); // stop: calls-out
    return before + result;        // stop: called
}

/* Its second stop has a pointer into the memory that did not exist at the first. */
__attribute__((export_name("grows"))) int grows(void)
{
    unsigned long pages = __builtin_wasm_memory_size(0); // stop: before-growing
    __builtin_wasm_memory_grow(0, 1);
    // shows: fresh = 0x20000 { * = 77 }
    int* fresh = (int*) (pages * 65536);
    *fresh = 77;
    return *fresh; // stop: grown
}

/* It traps where `divisor` is 0. */
__attribute__((export_name("divides"))) int divides(int divisor)
{
    int dividend = 12;
    return dividend / divisor; // stop: divides
}

/* Its argument is what it throws; run() has it throw nothing. */
__attribute__((export_name("throws"))) int throws(int* thrown)
{
    if (thrown != 0)
        __builtin_wasm_throw(0, thrown);
    return 0;
}

/// returns: 1
__attribute__((export_name("run"))) int run(void)
{
    if (nested(source) != 460)
        return -__LINE__;
    if (callsOut(5) != 111)
        return -__LINE__;
    if (calledBack(5) != 10)
        return -__LINE__;
    if (grows() != 77)
        return -__LINE__;
    if (divides(4) != 3)
        return -__LINE__;
    if (throws(0) != 0)
        return -__LINE__;
    source = 1; // stop: run
    return 1;
}
