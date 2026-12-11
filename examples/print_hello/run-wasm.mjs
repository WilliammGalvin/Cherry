// Minimal wasm host for Cherry-compiled modules.
// Provides the `env` imports the compiler emits for `extern fn` decls
// (e.g. env.puts) and calls the exported `main`. Mirrors the embedded
// host `orchard run --target wasm32` uses; prefer that when available.
//
// Usage: node run-wasm.mjs [path-to.wasm]
// The default path is build/print_hello.wasm next to this script, so
// the script works from any working directory.
import { readFile } from "node:fs/promises";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const defaultPath = join(
  dirname(fileURLToPath(import.meta.url)),
  "build",
  "print_hello.wasm",
);
const path = process.argv[2] ?? defaultPath;
const bytes = await readFile(path);

let memory = null;
const readStr = (ptr) => {
  if (memory === null) return "";
  const view = new Uint8Array(memory.buffer);
  let out = "";
  for (let i = ptr; i >= 0 && i < view.length && view[i] !== 0; i++)
    out += String.fromCharCode(view[i]);
  return out;
};

const imports = {
  env: {
    puts: (ptr) => {
      const s = readStr(ptr);
      process.stdout.write(s + "\n");
      return s.length;
    },
    putchar: (c) => {
      const b = c & 0xff;
      process.stdout.write(String.fromCharCode(b));
      return b;
    },
  },
};

let instance;
try {
  instance = new WebAssembly.Instance(new WebAssembly.Module(bytes), imports);
} catch (e) {
  process.stderr.write(
    "error: cannot instantiate wasm module: " + e.message + "\n",
  );
  process.exit(2);
}
memory = instance.exports.memory;
if (typeof instance.exports.main !== "function") {
  process.stderr.write("error: wasm module has no exported main\n");
  process.exit(2);
}
const rc = instance.exports.main();
process.exitCode = rc & 0xff;
