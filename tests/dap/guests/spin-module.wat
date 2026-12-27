;; SPDX-License-Identifier: Apache-2.0
;; A core module whose function never ends and never waits.
(module
  (func (export "run")
    (loop $again (br $again))))
