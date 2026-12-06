;; SPDX-License-Identifier: Apache-2.0
;;
;; The guest of the cache-invariant tests (tests/cli/cache_invariants.py): no imports, so that `run` takes it;
;; one function of two arguments.
(module
  (func (export "add") (param $a i32) (param $b i32) (result i32)
    (i32.add (local.get $a) (local.get $b))))
