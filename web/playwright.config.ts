import { defineConfig } from "@playwright/test";

export default defineConfig({
  testDir: "tests",
  workers: 1,
  reporter: "list",
  outputDir: "../.tools/playwright",
  // Uses the browser that comes with Windows instead of downloading one.
  use: { channel: process.env.OPENSPEAK_BROWSER ?? "msedge", locale: "en-US" },
});
