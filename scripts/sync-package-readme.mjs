import { readFile, writeFile } from "node:fs/promises";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const root = resolve(dirname(fileURLToPath(import.meta.url)), "..");
for (const name of ["README.md", "LICENSE"]) {
  const source = await readFile(join(root, name));
  const target = join(root, "packages", "client", name);
  const current = await readFile(target).catch(() => null);
  if (!current?.equals(source)) {
    await writeFile(target, source);
    console.log(`Synchronized packages/client/${name}`);
  }
}
