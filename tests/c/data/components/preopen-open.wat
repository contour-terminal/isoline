;; SPDX-License-Identifier: Apache-2.0
;; A guest of one granted directory (P17b review focus 5, the preopen escape test): `try-open(path, path-flags,
;; open-flags, flags)` opens `path` with open-at in the first directory wasi:filesystem/preopens grants it, with the
;; flags as given (their bits as the WIT flags lower them), and drops what it opened. It returns 0 when the open
;; succeeded, else 1 | the error-code's case << 8.
(component
  (type $ec (variant (case "access") (case "already") (case "bad-descriptor") (case "busy") (case "deadlock") (case "quota") (case "exist") (case "file-too-large") (case "illegal-byte-sequence") (case "in-progress") (case "interrupted") (case "invalid") (case "io") (case "is-directory") (case "loop") (case "too-many-links") (case "message-size") (case "name-too-long") (case "no-device") (case "no-entry") (case "no-lock") (case "insufficient-memory") (case "insufficient-space") (case "not-directory") (case "not-empty") (case "not-recoverable") (case "unsupported") (case "no-tty") (case "no-such-device") (case "overflow") (case "not-permitted") (case "pipe") (case "read-only") (case "invalid-seek") (case "text-file-busy") (case "cross-device") (case "other" (option string))))
  (type $pf (flags "symlink-follow"))
  (type $of (flags "create" "directory" "exclusive" "truncate"))
  (type $df (flags "read" "write" "file-integrity-sync" "data-integrity-sync" "requested-write-sync" "mutate-directory"))
  (import "wasi:filesystem/types@0.3.2" (instance $types
    (export "descriptor" (type $d (sub resource)))
    (export "error-code" (type $e (eq $ec)))
    (export "path-flags" (type $pfe (eq $pf)))
    (export "open-flags" (type $ofe (eq $of)))
    (export "descriptor-flags" (type $dfe (eq $df)))
    (export "[method]descriptor.open-at"
      (func async (param "self" (borrow $d)) (param "path-flags" $pfe) (param "path" string)
                  (param "open-flags" $ofe) (param "flags" $dfe) (result (result (own $d) (error $e)))))))
  (alias export $types "descriptor" (type $descriptor))
  (alias export $types "[method]descriptor.open-at" (func $open-at))
  (type $preopens-type
    (instance
      (alias outer 1 $descriptor (type))
      (export "descriptor" (type (eq 0)))
      (type (own 1))
      (type (tuple 2 string))
      (type (list 3))
      (type (func (result 4)))
      (export "get-directories" (func (type 5)))))
  (import "wasi:filesystem/preopens@0.3.2" (instance $preopens (type $preopens-type)))
  (alias export $preopens "get-directories" (func $get-directories))
  (core module $libc
    (memory (export "mem") 1)
    (global $next (mut i32) (i32.const 32768))
    (func (export "realloc") (param i32 i32 i32 i32) (result i32)
      (local $at i32)
      (local.set $at (i32.and (i32.add (global.get $next) (i32.const 7)) (i32.const -8)))
      (global.set $next (i32.add (local.get $at) (local.get 3)))
      (if (i32.gt_u (global.get $next) (i32.mul (memory.size) (i32.const 65536)))
        (then (drop (memory.grow
          (i32.add (i32.div_u (i32.sub (global.get $next) (i32.mul (memory.size) (i32.const 65536))) (i32.const 65536))
                   (i32.const 1))))))
      (local.get $at)))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (alias core export $libc "realloc" (core func $realloc))
  (core func $open-at-l (canon lower (func $open-at) (memory $mem) (realloc $realloc)))
  (core func $get-directories-l (canon lower (func $get-directories) (memory $mem) (realloc $realloc)))
  (core func $drop-descriptor (canon resource.drop $descriptor))
  (core func $return (canon task.return (result u32)))
  (core module $m
    (import "" "mem" (memory 1))
    (import "" "return" (func $return (param i32)))
    (import "" "open-at" (func $open-at (param i32 i32 i32 i32 i32 i32 i32)))
    (import "" "get-directories" (func $get-directories (param i32)))
    (import "" "drop-descriptor" (func $drop-descriptor (param i32)))
    ;; The granted directory's handle, taken from get-directories at the first call.
    (global $base (mut i32) (i32.const 0))
    (func $impl (param $at i32) (param $length i32) (param $pf i32) (param $of i32) (param $df i32) (result i32)
      (if (i32.eqz (global.get $base)) (then
        (call $get-directories (i32.const 20000))
        (if (i32.eqz (i32.load (i32.const 20004))) (then unreachable))
        (global.set $base (i32.load (i32.load (i32.const 20000))))))
      (call $open-at (global.get $base) (local.get $pf) (local.get $at) (local.get $length) (local.get $of)
                     (local.get $df) (i32.const 20100))
      (if (result i32) (i32.eqz (i32.load8_u (i32.const 20100)))
        (then
          (call $drop-descriptor (i32.load (i32.const 20104)))
          (i32.const 0))
        (else (i32.or (i32.const 1) (i32.shl (i32.load8_u (i32.const 20104)) (i32.const 8))))))
    (func (export "try-open") (param $at i32) (param $length i32) (param $pf i32) (param $of i32) (param $df i32)
      (call $return (call $impl (local.get $at) (local.get $length) (local.get $pf) (local.get $of) (local.get $df)))))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "return" (func $return))
    (export "open-at" (func $open-at-l))
    (export "get-directories" (func $get-directories-l))
    (export "drop-descriptor" (func $drop-descriptor))))))
  (func (export "try-open") async (param "path" string) (param "path-flags" u32) (param "open-flags" u32)
                                  (param "flags" u32) (result u32)
    (canon lift (core func $i "try-open") async (memory $mem) (realloc $realloc))))
