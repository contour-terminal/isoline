;; SPDX-License-Identifier: Apache-2.0
;; A guest that is not valid text: the host reports where, and fails.
(module
  (func (export "greet") i32.bogus))
