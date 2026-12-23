/// <reference types="vite/client" />

interface ImportMetaEnv {
  /** API origin prefix. Empty (default) = same origin; the Pages Function proxies `/api/*`. */
  readonly VITE_API_BASE?: string;
}

interface ImportMeta {
  readonly env: ImportMetaEnv;
}
