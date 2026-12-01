// Minimal wasm host for Cherry-compiled modules.
// Provides the `env` imports the compiler emits for `extern fn` decls
// (e.g. env.puts) and calls the exported `main`.
//
// Usage: node run-wasm.mjs [path-to.wasm]
import { readFile } from "node:fs/promises";

const path = process.argv[2] ?? "build/print_hello.wasm";
const bytes = await readFile(path);

let memory = null;
const text = (ptr) => {
  const view = new Uint8Array(memory.buffer);
  let out = "";
  for (let i = ptr; view[i] !== 0; i++) out += String.fromCharCode(view[i]);
  return out;
};

const imports = {
  env: {
    puts: (ptr) => {
      const s = text(ptr);
      process.stdout.write(s + "\n");
      return s.length;
    },
    putchar: (c) => {
      process.stdout.write(String.fromCharCode(c));
      return c;
    },
  },
};

const mod = new WebAssembly.Module(bytes);
const instance = new WebAssembly.Instance(mod, imports);
memory = instance.exports.memory;

const rc = instance.exports.main();
console.log(`[wasm] exit: ${rc}`);
process.exitCode = rc & 0xff;
