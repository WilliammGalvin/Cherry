// Minimal LSP server for Pit: diagnostics + hover over stdio.
// Speaks JSON-RPC with Content-Length framing. Run with
// `orchard lsp` or `./build/tools/pit-lsp`.
#pragma once

#include <iosfwd>
#include <string>
#include <string_view>

namespace pit::lsp {

// Runs the message loop until `exit` or EOF. Returns the process exit code
// (non-zero when the transport closed without a shutdown request).
int run(std::istream &in, std::ostream &out, std::string_view version);

} // namespace pit::lsp
