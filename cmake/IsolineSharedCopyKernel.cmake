# SPDX-License-Identifier: Apache-2.0
#
# The per-target kernel of sharedCopy() (src/isoline/runtime/SharedBulk.hpp, plan D5): which source, if any,
# implements memory.copy on a shared memory for the build's target, and in which calling convention. A target
# without a kernel copies in relaxed C++ steps. tests/cmake/shared-copy-kernel_test.cmake drives the decision
# row by row, the bad tables included.

# The kernel rows, first match wins:
#     architecture|system|frontend|source|abi
# architecture is x86_64 or arm64 (an ARM64EC build is neither: it takes no row); system is Windows or other;
# frontend is the compiler's front-end variant (GNU or MSVC); `*` matches anything. source is relative to
# src/isoline/, `-` for none; it is assembled as ASM_MASM where it ends in .asm, else as ASM (preprocessed GNU
# syntax). abi is the calling convention the source implements for that target: win64 (rcx, rdx, r8; rdi and
# rsi callee-saved), sysv (rdi, rsi, rdx), aapcs64 (x0, x1, x2), or none.
#
# SharedCopyX86_64.S implements both x86-64 conventions, chosen by the target's _WIN32, so MinGW and
# clang targeting windows-gnu take it as win64. SharedCopyArm64.S carries ELF and Mach-O directives only, so a
# Windows arm64 target copies in C++ steps (D5 allows the fallback there).
set(ISOLINE_SHARED_COPY_KERNEL_ROWS
    "x86_64|Windows|MSVC|runtime/SharedCopyX86_64.asm|win64"
    "x86_64|Windows|GNU|runtime/SharedCopyX86_64.S|win64"
    "x86_64|other|GNU|runtime/SharedCopyX86_64.S|sysv"
    "arm64|Windows|*|-|none"
    "arm64|other|GNU|runtime/SharedCopyArm64.S|aapcs64"
    "*|*|*|-|none")

# The conventions a system's targets call with, per architecture: `system|architecture|abi,…`. A row that
# selects a kernel of another convention for such a target is refused, as it would corrupt its caller's
# registers (a System V kernel called with the Win64 convention reads its arguments from the wrong registers
# and clobbers the caller's rdi and rsi). A kernel selected for a pair this table does not list is refused too.
set(ISOLINE_SHARED_COPY_KERNEL_ABIS
    "Windows|x86_64|win64,none"
    "Windows|arm64|none"
    "other|x86_64|sysv,none"
    "other|arm64|aapcs64,none")

# Decides the kernel of a target from @p rows.
#     isoline_shared_copy_kernel_decision(<source> <abi> <refusal> <architecture> <system> <frontend> <rows>)
# Sets <source> to the row's source (empty for none), <abi> to its convention, and <refusal> to why the row may
# not be used for the target (empty where it may); the configure turns a refusal into a FATAL_ERROR.
function(isoline_shared_copy_kernel_decision sourceVariable abiVariable refusalVariable architecture system
         frontend rows)
    set(source "")
    set(abi none)
    set(refusal "")
    set(matched FALSE)
    foreach(row IN LISTS rows)
        string(REPLACE "|" ";" fields "${row}")
        list(GET fields 0 rowArchitecture)
        list(GET fields 1 rowSystem)
        list(GET fields 2 rowFrontend)
        list(GET fields 3 rowSource)
        list(GET fields 4 rowAbi)
        if((rowArchitecture STREQUAL "*" OR rowArchitecture STREQUAL architecture)
           AND (rowSystem STREQUAL "*" OR rowSystem STREQUAL system)
           AND (rowFrontend STREQUAL "*" OR rowFrontend STREQUAL frontend))
            if(NOT rowSource STREQUAL "-")
                set(source "${rowSource}")
            endif()
            set(abi "${rowAbi}")
            set(matched TRUE)
            break()
        endif()
    endforeach()
    if(NOT matched)
        set(refusal "no shared copy kernel row matches ${architecture}/${system}/${frontend}")
    elseif(source AND abi STREQUAL "none")
        set(refusal "the kernel row ${source} for ${architecture}/${system}/${frontend} names no calling convention")
    else()
        set(allowed "")
        foreach(row IN LISTS ISOLINE_SHARED_COPY_KERNEL_ABIS)
            string(REPLACE "|" ";" fields "${row}")
            list(GET fields 0 abiSystem)
            list(GET fields 1 abiArchitecture)
            if(abiSystem STREQUAL system AND abiArchitecture STREQUAL architecture)
                list(GET fields 2 allowed)
                string(REPLACE "," ";" allowed "${allowed}")
            endif()
        endforeach()
        if(source AND NOT allowed)
            # A pair without a row has no known convention (an ARM64EC or multi-architecture build, s390x), so no
            # kernel can be shown to match it: such a target copies in C++ steps.
            string(CONCAT refusal "the shared copy kernel ${source} is selected for ${architecture}/${system}, "
                                  "whose calling convention ISOLINE_SHARED_COPY_KERNEL_ABIS does not list")
        elseif(source AND NOT abi IN_LIST allowed)
            list(JOIN allowed " or " allowedText)
            string(CONCAT refusal "the shared copy kernel ${source} implements the ${abi} convention, but a "
                                  "${architecture} ${system} target calls with ${allowedText}")
        endif()
    endif()
    set(${sourceVariable} "${source}" PARENT_SCOPE)
    set(${abiVariable} "${abi}" PARENT_SCOPE)
    set(${refusalVariable} "${refusal}" PARENT_SCOPE)
endfunction()
