/* SPDX-License-Identifier: Apache-2.0 */
/* A wasip3 command. The first letter of its argument says how it ends. It has one thread, as every program of the
   SDK's libraries for wasm32-wasip3 has. The tests of a debugger on a component store stop in its functions, by their
   names. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

__attribute__((noinline)) int twice(int value)
{
    return 2 * value;
}

__attribute__((noinline)) int waited(int value)
{
    return value + 1;
}

__attribute__((noinline)) void trapping(void)
{
    __builtin_trap();
}

int main(int argc, char** argv)
{
    char const* const how = argc > 1 ? argv[1] : "none";
    int sum = twice(1);
    sum += twice(2);
    char byte = 0;
    switch (how[0])
    {
        case 's': /* sleep */
            usleep(1000);
            sum = waited(sum);
            break;
        case 'r': /* read */
            sum += (int)read(STDIN_FILENO, &byte, 1);
            sum = waited(sum);
            break;
        case 'e': /* exit */
            exit(5);
        case 't': /* trap */
            trapping();
            break;
        default: break;
    }
    printf("sum %d\n", sum);
    return 0;
}
