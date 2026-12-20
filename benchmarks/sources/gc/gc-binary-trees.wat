;; SPDX-License-Identifier: Apache-2.0
;;
;; gc-binary-trees: allocation and collection, the binary-trees shape. run() first builds a long-lived tree of
;; depth 14, which stays live in a global through every collection; each iteration then builds and walks
;; short-lived trees, 16 of depth 4, 8 of depth 6, 4 of depth 8 and 2 of depth 10 (about 6,000 nodes), all
;; garbage once walked, and walks the long-lived tree's left spine.
;;
;; build-guests: features = reference-types,function-references,gc
(module
  (type $node (struct (field $left (ref null $node)) (field $right (ref null $node))))

  ;; The tree that lives through every collection.
  (global $longLived (mut (ref null $node)) (ref.null $node))

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; A complete tree of @depth: a leaf has two null children.
  (func $build (param $depth i32) (result (ref $node))
    (if (result (ref $node)) (i32.eqz (local.get $depth))
      (then (struct.new $node (ref.null $node) (ref.null $node)))
      (else
        (struct.new $node
          (call $build (i32.sub (local.get $depth) (i32.const 1)))
          (call $build (i32.sub (local.get $depth) (i32.const 1)))))))

  ;; How many nodes the tree holds.
  (func $count (param $tree (ref null $node)) (result i32)
    (if (result i32) (ref.is_null (local.get $tree))
      (then (i32.const 0))
      (else
        (i32.add (i32.const 1)
          (i32.add (call $count (struct.get $node $left (local.get $tree)))
                   (call $count (struct.get $node $right (local.get $tree))))))))

  ;; @trees trees of @depth, each built, counted and dropped; returns the nodes counted.
  (func $churn (param $depth i32) (param $trees i32) (result i32)
    (local $total i32)
    (block $done
      (loop $next
        (br_if $done (i32.eqz (local.get $trees)))
        (local.set $total (i32.add (local.get $total) (call $count (call $build (local.get $depth)))))
        (local.set $trees (i32.sub (local.get $trees) (i32.const 1)))
        (br $next)))
    (local.get $total))

  ;; The length of the long-lived tree's left spine.
  (func $spine (result i32)
    (local $tree (ref null $node)) (local $length i32)
    (local.set $tree (global.get $longLived))
    (block $done
      (loop $down
        (br_if $done (ref.is_null (local.get $tree)))
        (local.set $length (i32.add (local.get $length) (i32.const 1)))
        (local.set $tree (struct.get $node $left (local.get $tree)))
        (br $down)))
    (local.get $length))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $nodes i32)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (global.set $longLived (call $build (i32.const 14)))
    (local.set $checksum
      (call $mix (local.get $checksum) (i64.extend_i32_u (call $count (global.get $longLived)))))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        (local.set $nodes
          (i32.add (i32.add (call $churn (i32.const 4) (i32.const 16)) (call $churn (i32.const 6) (i32.const 8)))
                   (i32.add (call $churn (i32.const 8) (i32.const 4)) (call $churn (i32.const 10) (i32.const 2)))))
        (local.set $checksum
          (call $mix (local.get $checksum)
            (i64.add (i64.extend_i32_u (local.get $nodes))
                     (i64.extend_i32_u (i32.add (call $spine) (local.get $iteration))))))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
