;; The runner's component feature set admits the staged gates (SpecRunner.cpp, componentFeaturesNamed;
;; tests/CMakeLists.txt, spec-selftest-component-async): under `--component-features cm-async` an async
;; lift reaches the validator's async rules, which refuse a post-return function; were the staged gate
;; refused, the feature gate would answer instead.
(assert_invalid
  (component
    (core module $m
      (func (export "f") (result i32) (i32.const 0))
      (func (export "post")))
    (core instance $i (instantiate $m))
    (func (export "f") async (result u32)
      (canon lift (core func $i "f") async (post-return (core func $i "post")))))
  "cannot specify post-return function in async")
