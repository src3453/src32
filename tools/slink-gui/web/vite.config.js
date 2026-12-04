import { defineConfig } from 'vite';

// `npm run dev` beside `server.py --dev`. The server checks the Host header, so
// the proxy rewrites it; the Origin stays Vite's, which --dev allows.
export default defineConfig({
  server: {
    host: '127.0.0.1',
    port: 5173,
    strictPort: true,
    proxy: {
      '/api': { target: 'http://127.0.0.1:8760', changeOrigin: true },
      '/ws': { target: 'ws://127.0.0.1:8760', ws: true, changeOrigin: true },
    },
  },
});
