import * as vscode from 'vscode';
import {
  LanguageClient,
  LanguageClientOptions,
  ServerOptions,
} from 'vscode-languageclient/node';

let client: LanguageClient | undefined;

export async function activate(
  context: vscode.ExtensionContext,
): Promise<void> {
  const config = vscode.workspace.getConfiguration('pit.lsp');
  const serverOptions: ServerOptions = {
    command: config.get<string>('command', 'orchard'),
    args: config.get<string[]>('args', ['lsp']),
  };
  const clientOptions: LanguageClientOptions = {
    documentSelector: [{ scheme: 'file', language: 'pit' }],
    synchronize: {
      fileEvents: vscode.workspace.createFileSystemWatcher('**/*.pit'),
    },
  };

  client = new LanguageClient(
    'pit',
    'Pit Language Server',
    serverOptions,
    clientOptions,
  );
  context.subscriptions.push(client);
  try {
    await client.start();
  } catch (error) {
    // A missing `orchard` binary lands here; tell the user which
    // setting fixes it instead of failing silently.
    const message = error instanceof Error ? error.message : String(error);
    void vscode.window.showErrorMessage(
      `Failed to start the Pit language server (${message}). ` +
        'Check the pit.lsp.command setting.',
    );
  }
}

export async function deactivate(): Promise<void> {
  if (client !== undefined) {
    try {
      await client.stop();
    } catch {
      // Already stopped (e.g. failed to start); nothing to clean up.
    }
    client = undefined;
  }
}
