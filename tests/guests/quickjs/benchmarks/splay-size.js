/* Octane's Splay at a quarter of its tree (2000 nodes, not 8000), read by SplaySetup after splay.js defined
 * it: the full tree takes the interpreter minutes per engine under a sanitizer, almost all of it in the setup,
 * and a quarter keeps the benchmark's allocation and collection pattern (each node's payload tree, the
 * modifications per run). The output is the same: Splay checks the tree's size against this value. */
kSplayTreeSize = 2000;
