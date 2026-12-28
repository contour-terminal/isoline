// SPDX-License-Identifier: Apache-2.0
// Tells VS Code how to start `isoline debug`; everything else is the debug adapter's (docs/debugging.md).
const vscode = require("vscode");

function activate(context) {
    context.subscriptions.push(
        vscode.debug.registerDebugAdapterDescriptorFactory("isoline", {
            createDebugAdapterDescriptor() {
                const path = vscode.workspace.getConfiguration("isoline").get("path", "isoline");
                return new vscode.DebugAdapterExecutable(path, ["debug"]);
            }
        })
    );
}

function deactivate() {}

module.exports = { activate, deactivate };
