// Puts everything the plugin needs into its folder: one file of code, the pictures and the licenses.
import { build } from "esbuild";
import { readFileSync, writeFileSync } from "node:fs";

import { draw } from "./images.mjs";

const folder = "io.github.bonkersger.openspeak.sdPlugin";
const result = await build({
  entryPoints: ["src/plugin.ts"],
  outfile: `${folder}/bin/plugin.mjs`,
  bundle: true,
  platform: "node",
  format: "esm",
  target: "node24",
  // Parts of the libraries are older modules, which ask for this.
  banner: { js: 'import { createRequire } from "node:module"; const require = createRequire(import.meta.url);' },
  metafile: true,
  logLevel: "warning",
});
draw(`${folder}/imgs`);

const packages = new Set(
  Object.keys(result.metafile.inputs).flatMap((path) => path.match(/^(.*node_modules\/(?:@[^/]+\/)?[^/]+)\//)?.[1] ?? []),
);
const licenses = [...packages].sort().map((path) => {
  const { name, version, license } = JSON.parse(readFileSync(`${path}/package.json`, "utf8"));
  for (const file of ["LICENSE", "LICENSE.md", "LICENSE.txt", "license"])
    try {
      return `${name} ${version}\n\n${readFileSync(`${path}/${file}`, "utf8").trim()}\n`;
    } catch {}
  if (license !== "MIT") throw new Error(`${name} comes without its license`);
  return `${name} ${version}\n\nLicense: ${license}\n`;
});
const own = "OpenSpeak for Stream Deck is free software under the GNU AGPL 3.0:\nhttps://github.com/bonkersGER/openspeak\n";
writeFileSync(`${folder}/LICENSES.txt`, [own, ...licenses].join(`\n${"-".repeat(80)}\n\n`));
