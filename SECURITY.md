# Security policy

Isoline runs untrusted WebAssembly inside a host process. A guest that gets out of that box is a
security problem, and we want to hear about it.

## Supported versions

| Version                 | Supported |
| ----------------------- | --------- |
| `master`                | yes       |
| The latest release      | yes       |
| Every earlier release   | no        |

Isoline is under active development, so fixes land on `master` first and go into the next release.

## Reporting a vulnerability

Please report it privately, through GitHub's private vulnerability reporting: open the repository's
**Security** tab and press **Report a vulnerability**. Do not open a public issue, pull request or
discussion for it.

A useful report names the commit or release, the execution engine and the platform, and carries a
guest module or a host program that shows the problem, with what you expected and what happened
instead.

## What is in scope

A vulnerability is anything that lets a guest module break the guarantees the runtime gives its host:

- **Escaping the sandbox:** reading or writing host memory outside the guest's own memories, tables and
  globals, calling a host function it was not given, or reaching any other host state.
- **Crashing the host:** a guest, or a module being decoded, validated or compiled, that makes the host
  process crash, abort, hang outside the guest's own execution, or corrupt its own state.
- **Exceeding its limits:** a guest that uses more memory, table space, stack or any other resource
  than the host configured, or that keeps running after it was interrupted.
- **Memory-safety bugs in the runtime itself:** an out-of-bounds access, a use-after-free, a data race
  or other undefined behaviour in Isoline's code is a vulnerability, whether or not an exploit is known.

These are not vulnerabilities, and an ordinary issue is the right place for them:

- A guest that is slow, or that uses a lot of memory or time, while staying within the limits its host
  set.
- A host program that misuses the embedding API against its documented preconditions.
- Bugs in the tools that only build or test Isoline (the benchmark harness, scripts, CI), unless they
  reach the libraries Isoline ships.

## What to expect

Isoline is maintained by a small team, so these are aims, not promises:

- We will acknowledge a report within a week or so.
- We will tell you whether we consider it a vulnerability, and keep you posted while we work on a fix.
- We will publish a GitHub security advisory once a fix is available, and credit you in it unless you
  would rather not be named.

Please give us a reasonable time to fix the problem before you disclose it publicly.
