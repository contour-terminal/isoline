;;; dape.el --- Isoline with dape -*- lexical-binding: t -*-
;; SPDX-License-Identifier: Apache-2.0
;; Emacs with dape (https://github.com/svaante/dape): load this file, then `M-x dape' and `isoline'.
(with-eval-after-load 'dape
  (add-to-list 'dape-configs
               '(isoline
                 modes (c-mode c-ts-mode c++-mode c++-ts-mode)
                 command "isoline"
                 command-args ("debug")
                 command-cwd dape-command-cwd
                 :request "launch"
                 :program (lambda () (expand-file-name "program.wasm" (dape-command-cwd))))))
;;; dape.el ends here
