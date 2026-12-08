;; start (P21 D13, not a row): an agent that returns at once. Its instruction count is each column's process start
;; (the load, the compilation, the instantiation), which benchmark.py takes from every single-agent row's count, so
;; that a row compares the kernels alone, as P4's counts at N less at 0 do.
(module
  (import "env" "mem" (memory 1 4 shared))
  (func (export "agent") (param $agent i32) (result i64 i64 i64 i64 i64)
    (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0)))
