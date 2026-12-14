import react from "@vitejs/plugin-react";
import { defineConfig } from "vite";

export default defineConfig({
  base: "/admin/",
  plugins: [react()],
  build: {
    // Embedded data would be refused by the content security policy of the server.
    assetsInlineLimit: 0,
  },
  // For `npm run dev` next to a running server.
  server: { proxy: { "/api": "http://127.0.0.1:9870" } },
});
