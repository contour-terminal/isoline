;; SPDX-License-Identifier: Apache-2.0
;;
;; gc-large-retained-heap: a large live heap through many collections, Cheney's worst case, where every live
;; byte is copied by each one. run() first retains 256 MiB from an array of 32,768 slots in a global: each
;; slot holds a pair of chunks, a chunk being a struct holding a 4 KiB i64 array and a link, the first chunk
;; linked to the second, which only it reaches. Each iteration then allocates 16 MiB of garbage (2,048 arrays
;; of 8 KiB, each read once) and replaces the pairs of 64 LCG-chosen slots, the old pairs becoming garbage, so
;; that the live heap stays the same and a collection comes every 16 iterations or so, copying all of it.
;; The live heap stays below half of Isoline's default heap (StoreLimits::maxGcHeapBytes, both semispaces)
;; and within WAMR's 1 GiB.
;;
;; build-guests: features = reference-types,function-references,gc
(module
  (type $payload (array (mut i64)))
  (type $chunk (struct (field $data (ref $payload)) (field $previous (ref null $chunk))))
  (type $chunks (array (mut (ref null $chunk))))

  ;; The retained chunks, live through every collection.
  (global $retained (mut (ref null $chunks)) (ref.null $chunks))

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; The next state of the 32-bit LCG.
  (func $next (param $seed i32) (result i32)
    (i32.add (i32.mul (local.get $seed) (i32.const 1103515245)) (i32.const 12345)))

  ;; A chunk of 512 elements of @value, linked to @previous.
  (func $chunk (param $value i64) (param $previous (ref null $chunk)) (result (ref $chunk))
    (struct.new $chunk (array.new $payload (local.get $value) (i32.const 512)) (local.get $previous)))

  ;; The sum of the first element of every 512th slot's first chunk and the last of its second.
  (func $sample (param $retained (ref $chunks)) (result i64)
    (local $index i32) (local $sum i64) (local $chunk (ref $chunk)) (local $previous (ref null $chunk))
    (loop $next
      (local.set $chunk (ref.as_non_null (array.get $chunks (local.get $retained) (local.get $index))))
      (local.set $sum (i64.add (local.get $sum)
        (array.get $payload (struct.get $chunk $data (local.get $chunk)) (i32.const 0))))
      (local.set $previous (struct.get $chunk $previous (local.get $chunk)))
      (if (i32.eqz (ref.is_null (local.get $previous)))
        (then
          (local.set $sum (i64.add (local.get $sum)
            (array.get $payload (struct.get $chunk $data (local.get $previous)) (i32.const 511))))))
      (br_if $next (i32.lt_u (local.tee $index (i32.add (local.get $index) (i32.const 512))) (i32.const 32768))))
    (local.get $sum))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $retained (ref $chunks)) (local $index i32)
    (local $seed i32) (local $count i32) (local $garbage i64)
    (local $slot i32)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (local.set $retained (array.new_default $chunks (i32.const 32768)))
    (global.set $retained (local.get $retained))
    (loop $retain
      (array.set $chunks (local.get $retained) (local.get $index)
        (call $chunk (i64.extend_i32_u (local.get $index))
          (call $chunk (i64.extend_i32_u (i32.add (local.get $index) (i32.const 1))) (ref.null $chunk))))
      (br_if $retain (i32.ne (local.tee $index (i32.add (local.get $index) (i32.const 1))) (i32.const 32768))))
    (local.set $checksum (call $mix (local.get $checksum) (call $sample (local.get $retained))))
    (local.set $seed (i32.const 1))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        (local.set $garbage (i64.const 0))
        (local.set $count (i32.const 0))
        (loop $churn
          (local.set $garbage (i64.add (local.get $garbage)
            (array.get $payload
              (array.new $payload (i64.extend_i32_u (local.get $count)) (i32.const 1024))
              (i32.and (local.get $count) (i32.const 1023)))))
          (br_if $churn (i32.ne (local.tee $count (i32.add (local.get $count) (i32.const 1))) (i32.const 2048))))
        (local.set $count (i32.const 0))
        (loop $replace
          (local.set $seed (call $next (local.get $seed)))
          (local.set $slot (i32.and (i32.shr_u (local.get $seed) (i32.const 8)) (i32.const 32767)))
          (array.set $chunks (local.get $retained) (local.get $slot)
            (call $chunk (i64.add (local.get $garbage) (i64.extend_i32_u (local.get $slot)))
              (call $chunk (local.get $garbage) (ref.null $chunk))))
          (br_if $replace (i32.ne (local.tee $count (i32.add (local.get $count) (i32.const 1))) (i32.const 64))))
        (local.set $checksum
          (call $mix (local.get $checksum) (i64.add (local.get $garbage) (call $sample (local.get $retained)))))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
