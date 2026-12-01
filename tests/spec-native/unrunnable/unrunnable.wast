;; The native runner's self-test of modules loaded only (tests/CMakeLists.txt, spec-native-unrunnable): the
;; oracle records the first four as unrunnable. The first is refused as an unsupported proposal and passes; the
;; second's binary is deliberately another module's, so its parity check fails; the third validates and the
;; fourth is invalid, so neither is refused as unsupported. The last command uses a module loaded only, skipped.
(module (memory 1 1 shared))
(module (memory 1 1 shared))
(module (func (export "f")))
(module (memory 1 shared))
(invoke "f")
