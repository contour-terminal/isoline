# The cache and its trust model

The compiled engine can keep the code it makes, so that a module is compiled once and loaded many times. This page
says what you can trust that code for, and shows the calls a program makes to seal it, verify it and load it. It
does not repeat the object's format, the key's derivation or the cache directory's layout: [the cache's
contract](../reference/cache.md) does, and each section here links the part it rests on. Caching from the command
line needs none of this: `isoline run` does it for you, below.

## What is trusted, and against whom

Compiled code is native code: whatever the cache hands back runs with your process's rights. So the cache is a
trust boundary, and it keeps three promises ([threat model](../reference/cache.md#threat-model)):

1. **Nothing runs unless the key holder sealed it.** Every object carries an HMAC-SHA256 under a key that you, the
   embedder, hold and inject. A hash of the code without a key proves nothing: anyone who can change the code can
   change its hash too. An unkeyed hash is not integrity.
2. **Nothing the compiler reports is believed.** You compute the module's hash, the engine's identity and the cache
   key from your own inputs; the compiler hands back code and nothing else.
3. **Nothing of variable length is read before the MAC verifies.**

Two adversaries are in scope:

- **(a) A writer of the cache, or of an `.isoline` file, who cannot read the key**: a sandboxed program with access
  to the cache directory, a shared cache, a synced home. Tampering, truncation, swapping two entries and an object
  made with another key are all refused, and the refusal never runs any of it.
- **(b) A compromised compiler.** What it can do depends on who holds the key:
    - **In a split embedder**, where the process that compiles never holds the key, it can poison exactly one
      entry: the one of that module, that build and that engine identity.
    - **In the command-line tool**, one process that holds the key while it compiles, it can mint any object the
      user later runs. The tool therefore promises less: its objects are authenticated against *other writers* of
      the cache, not against the compiler inside the process that seals them.

Out of scope: another process of the same user that can read the key, which can do whatever the user can; keeping
an object's contents secret; and a compiler bug that makes wrong code from right input.

## Sealing and verifying an object

The key holder compiles a module, then seals the code under its key from its own inputs:

```cpp
--8<-- "examples/website/Objects.hpp:seal"
```

The object's bytes can now leave the process: as an `.isoline` file, as a cache entry, over a socket. Whatever
comes back is attacker-controlled until it verifies under the same key:

```cpp
--8<-- "examples/website/seal_and_verify.cpp:verify"
```

Only a verified object loads, and the load checks again what the code assumes about the build, the engine and this
host ([what a load re-checks](../reference/cache.md#what-a-load-re-checks)):

```cpp
--8<-- "examples/website/Objects.hpp:load"
```

```text
--8<-- "examples/website/seal_and_verify.expected.txt"
```

There is no call that loads code from bytes that did not verify: the engine takes a `VerifiedObject`, which only
`verifyObject()` and `sealObject()` make, or a `TrustedChannelObject` (below).

## A tampered object

Flip one bit anywhere in an object, and its MAC no longer verifies. The refusal is named, and nothing is loaded:

```cpp
--8<-- "examples/website/refused_tamper.cpp:tamper"
```

```text
--8<-- "examples/website/refused_tamper.expected.txt"
```

## Rotating the key

The key id is part of every object. An object sealed under an old key is refused under the new one as another
key's, before its MAC is computed, and is made again from the module:

```cpp
--8<-- "examples/website/key_rotation.cpp:rotate"
```

```text
--8<-- "examples/website/key_rotation.expected.txt"
```

Keep the key where only the key holder can read it, and never hand it to a process that compiles. The command-line
tool keeps its own per-user key; deleting that key file rotates it ([key custody](../reference/cache.md#key-custody)).

## A key holder with a cache

A real key holder looks an entry up before it compiles, and stores what it sealed only after the engine accepted it.
[The embedding contract](../reference/embedding.md#precompiled-code-and-the-cache) shows that loop with a
`cache::Cache` over its storage, and says what each call refuses.

## Splitting the key holder from the guest

When the process that runs guests is not the one that holds the key, the key holder verifies the object in its own
private memory and sends *those bytes*, by copy or as a sealed memory file, never a path or a descriptor of the
cache entry, which a writer of the cache could change in between. The receiver, which holds no key, takes them with
`cache::acceptFromTrustedChannel()`. The steps are [the hand-off
contract](../reference/cache.md#engine-free-and-the-hand-off-contract).

## From the command line

`isoline run` compiles a module the first time and keeps its code in the per-user cache; later runs load it.
`--no-cache` neither reads nor writes the cache:

```console
--8<-- "examples/website/cli/run-cached.console"
```

An `.isoline` file made with another key (another user's, or before a rotation) is refused, with the advice to make
it again:

```console
--8<-- "examples/website/cli/run-foreign-object.console"
```

The tests that run these transcripts give the tool a key and a cache of its own, and check that your own key and
cache directories are as they were afterwards.
