import { createRequire } from "node:module";
import { mkdir, copyFile } from "node:fs/promises";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";
const require = createRequire(import.meta.url),
  root = fileURLToPath(new URL("../", import.meta.url));
const output = join(root, "public/licenses");
await mkdir(output, { recursive: true });
// Runtime code and the bundled OFL-1.1 interface fonts.
for (const name of [
  "react",
  "react-dom",
  "scheduler",
  "@fontsource-variable/manrope",
  "@fontsource-variable/cormorant-garamond",
  "@fontsource-variable/jetbrains-mono",
]) {
  const manifest =
    name === "react" || name === "react-dom" || name === "scheduler"
      ? require.resolve(name + "/package.json")
      : join(root, "node_modules", name, "package.json");
  await copyFile(
    join(dirname(manifest), "LICENSE"),
    join(
      output,
      name.replace(/^@fontsource-variable\//, "font-") + "-LICENSE.txt",
    ),
  );
}
