;; SPDX-License-Identifier: Apache-2.0
;; Imports the host's asynchronous local:host/api#slow and re-exports it (tests/c/async_test.c).
(component
  (import "local:host/api" (instance $api
    (export "slow" (func async (param "x" u32) (result u32)))
  ))
  (alias export $api "slow" (func $slow))
  (export "slow" (func $slow))
)
