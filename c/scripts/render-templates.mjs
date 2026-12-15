#!/usr/bin/env node
/**
 * render-templates.mjs - Render real Astro HTML templates for libhw_website2.so.
 *
 * Uses the built Astro SSR bundle (dist/server/entry.mjs) with a local mock
 * /v1/games/ server so every page (including /hub/*, /settings/*, /uv, /sj,
 * /flash, /register, /404, and static content pages) carries real Astro
 * CSS/JS chunks, CSS-module class names, #eckey, and ._siteConfig_* tags.
 *
 * Usage:
 *   node c/scripts/render-templates.mjs [out_dir] [proxy_build_json]
 */
import crypto from "node:crypto";
import fs from "node:fs/promises";
import http from "node:http";
import path from "node:path";
import { fileURLToPath } from "node:url";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(scriptDir, "../..");
const outDir = path.resolve(
  process.argv[2] || path.join(repoRoot, "c/templates"),
);
const proxyBuildFile = path.resolve(
  process.argv[3] || path.join(repoRoot, "dist/server/proxy-build.json"),
);

process.env.HU_PROXY_BUILD_FILE = proxyBuildFile;
const buildManifest = JSON.parse(await fs.readFile(proxyBuildFile, "utf8"));
const seed = buildManifest.seed;

function huPath(label) {
  const seg = (l) =>
    crypto
      .createHash("sha256")
      .update(`${seed}:${l}`)
      .digest("base64url")
      .slice(0, 8);
  return `/cdn/${seg(`hu:${label}:a`)}/${seg(`hu:${label}:b`)}`;
}

function huToken(label, val) {
  const payload = Buffer.from(val, "utf8").toString("base64url");
  const sig = crypto
    .createHmac("sha256", seed)
    .update(`hu:${label}:${val}`)
    .digest("base64url")
    .slice(0, 16);
  return `${payload}.${sig}`;
}

const sampleGame = {
  id: "__W2_GAME_ID__",
  name: "__W2_GAME_NAME__",
  category: "action",
  categories: ["action"],
  type: "embed",
  src: "https://example.com/game",
  controls: [{ keys: ["wasd", "arrows", "Space"], label: "Move and Jump" }],
  imagePath: "/cdn/__W2_IMG__",
  launchPath: "/hub/?v=__W2_LAUNCH__",
  assetPath: "/cdn/__W2_ASSET__",
  playerPath: huPath("webretro"),
};

// Intercept /v1/games/* calls from Astro SSR components (createHUServerClient)
// so SSR templates render deterministic placeholders without hitting production.
const server = http.createServer((req, res) => {
  if (req.url && req.url.startsWith("/v1/games/")) {
    const rest = req.url.slice("/v1/games/".length).split("?")[0];
    res.writeHead(200, { "content-type": "application/json" });
    if (rest === "" || rest === "/") {
      if (req.url.includes("groupBy=category")) {
        res.end(
          JSON.stringify({
            groups: [
              { key: "action", label: "Action", games: [sampleGame], total: 1 },
            ],
          }),
        );
      } else {
        res.end(
          JSON.stringify({
            total: 1,
            page: 1,
            pages: 1,
            entries: [sampleGame],
            games: [sampleGame],
          }),
        );
      }
    } else {
      res.end(JSON.stringify(sampleGame));
    }
    return;
  }
  handler(req, res, () => {
    res.writeHead(404, { "content-type": "text/plain" });
    res.end("not handled by astro");
  });
});

// Override globalThis.fetch for requests aimed at https://holyunb.locker/v1/games/
// so SSR calls with Host: holyunb.locker hit our local mock server instead of live DNS.
const origFetch = globalThis.fetch;
let localPort = 0;
globalThis.fetch = (input, init) => {
  const urlStr =
    typeof input === "string"
      ? input
      : input instanceof URL
        ? input.toString()
        : input.url;
  if (urlStr && urlStr.includes("/v1/games/")) {
    const parsed = new URL(urlStr);
    const rewritten = `http://127.0.0.1:${localPort}${parsed.pathname}${parsed.search}`;
    return origFetch(rewritten, init);
  }
  return origFetch(input, init);
};

const { handler } = await import(path.join(repoRoot, "dist/server/entry.mjs"));
await new Promise((resolve) => server.listen(0, "127.0.0.1", resolve));
localPort = server.address().port;

function requestRoute(reqPath, cookie = "") {
  return new Promise((resolve, reject) => {
    const req = http.request(
      {
        host: "127.0.0.1",
        port: localPort,
        path: reqPath,
        method: "GET",
        headers: {
          Host: "holyunb.locker",
          "X-Forwarded-Proto": "https",
          ...(cookie ? { Cookie: cookie } : {}),
        },
      },
      (res) => {
        const chunks = [];
        res.on("data", (d) => chunks.push(d));
        res.on("end", () =>
          resolve({
            status: res.statusCode,
            body: Buffer.concat(chunks).toString("utf8"),
          }),
        );
      },
    );
    req.on("error", reject);
    req.end();
  });
}

await fs.mkdir(outDir, { recursive: true });

const specs = [
  ["index.html", "/", ""],
  ["index-sj.html", "/", "engine=2"],
  ["hub.html", "/hub/", ""],
  [
    "hub-play.html",
    `/hub/?v=${encodeURIComponent(huToken("launch", "__W2_GAME_ID__"))}`,
    "",
  ],
  ["hub-search.html", "/hub/?q=__W2_QUERY__", ""],
  ["hub-all.html", "/hub/all", ""],
  ["hub-apps.html", "/hub/apps", ""],
  ["hub-favorites.html", "/hub/favorites", ""],
  ["hub-category.html", "/hub/action", ""],
  ["settings.html", "/settings/", ""],
  ["settings-tabcloak.html", "/settings/tabcloak", ""],
  ["settings-uv.html", "/settings/uv", ""],
  ["uv.html", "/uv", ""],
  ["sj.html", "/sj", ""],
  ["flash.html", "/flash", ""],
  ["faq.html", "/faq", ""],
  ["credits.html", "/credits", ""],
  ["contact.html", "/contact", ""],
  ["privacy.html", "/privacy", ""],
  ["terms.html", "/terms", ""],
  ["cookies.html", "/cookies", ""],
  ["register-uv.html", "/register?uv", ""],
  ["register-sj.html", "/register?sj", ""],
  ["404.html", "/404", ""],
];

for (const [filename, reqPath, cookie] of specs) {
  const { status, body } = await requestRoute(reqPath, cookie);
  const expectedStatus = filename === "404.html" ? 404 : 200;
  if (status !== expectedStatus) {
    throw new Error(
      `Unexpected status ${status} (expected ${expectedStatus}) for ${reqPath} -> ${filename}`,
    );
  }
  await fs.writeFile(path.join(outDir, filename), body, "utf8");
  console.log(
    `Rendered ${filename.padEnd(24)} (${status}, ${body.length} bytes)`,
  );
}

server.close();
