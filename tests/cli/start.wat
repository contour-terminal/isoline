;; SPDX-License-Identifier: Apache-2.0
;;
;; The guest of the cache-invariant tests that need `run`'s default entry: no imports, an exported `_start`
;; that does nothing, so that a run of it prints nothing and exits 0.
(module
  (func (export "_start")))
