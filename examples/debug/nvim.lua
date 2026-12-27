-- SPDX-License-Identifier: Apache-2.0
-- Neovim with nvim-dap (https://github.com/mfussenegger/nvim-dap): put this in your configuration, or load it for
-- this directory with `:luafile nvim.lua`; then `:DapToggleBreakpoint` on a line of main.cpp and `:DapContinue`.
local dap = require("dap")

dap.adapters.isoline = {
  type = "executable",
  command = "isoline",
  args = { "debug" },
  -- `launch` is answered once the program is loaded and configured; a large one takes longer than the 4 s that
  -- nvim-dap waits before it warns.
  options = { initialize_timeout_sec = 30 },
}

dap.configurations.cpp = {
  {
    type = "isoline",
    request = "launch",
    name = "isoline",
    program = "${workspaceFolder}/program.wasm",
  },
}
