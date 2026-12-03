# <img src="./src/icons/hat.svg" style="width: 1em; vertical-align: middle"> Holy Unblocker Frontend 2

> NOW WITH 0% REACT CODE >:)
> Written in Astro, TypeScript, and SCSS

[JOIN OUR DISCORD](https://discord.gg/VZguJSmMcN)

## <img src="docs/quickstart.gif" alt="Quick Start" height="80px">

Host your own Holy Unblocker on a Debian 12 or 13 server. You need the
server's public IP and a domain whose DNS `A` record points at it. Open ports
22, 80 and 443 in the server's firewall, then run every command below on the
server over SSH.

### 1. Install Node.js from NodeSource

```sh
sudo apt update
sudo apt install -y curl git
curl -fsSL https://deb.nodesource.com/setup_26.x | sudo bash -
sudo apt install -y nodejs
node -v
```

`node -v` should print `v26` or newer. Other versions are listed at
<https://nodesource.com/products/distributions>. Debian's own `nodejs`
package is too old.

### 2. Clone, configure and build

```sh
git clone https://github.com/holy-unblocker/website2.git
cd website2
npm ci
cp config/config.example.js config/config.js
nano config/config.js
```

In `config/config.js`, change `host: "0.0.0.0"` to `host: "127.0.0.1"`, so
only the reverse proxy can reach port 8080. The example config needs nothing
else: it uses holyunb.locker's games catalog and hosts wisp on `/api/wisp`.

```sh
npm run build
```

### 3. Run it with PM2

```sh
sudo npm install -g pm2
pm2 start run-server.js --name holy
pm2 save
pm2 startup
```

`pm2 startup` prints one `sudo env PATH=...` line. Copy it, run it, then run
`pm2 save` again. Holy Unblocker now listens on `http://127.0.0.1:8080` and
comes back after a reboot. `pm2 logs holy` shows its output (Ctrl+C leaves
the logs).

After a `git pull`, run `npm ci && npm run build && pm2 restart holy`.

### 4. Put Caddy in front for HTTPS

The proxies need HTTPS (service workers only run on secure pages). Caddy gets
a Let's Encrypt certificate by itself, renews it, and passes the wisp
WebSocket through with no extra settings.

```sh
sudo apt install -y caddy
sudo nano /etc/caddy/Caddyfile
```

Replace the whole file with this, using your own domain:

```caddyfile
holy.example.com {
	reverse_proxy 127.0.0.1:8080
}
```

```sh
sudo systemctl reload caddy
```

Open `https://holy.example.com`. [./config/Caddyfile](./config/Caddyfile) is
a larger example with on-demand TLS and a separate wisp server.

### Alternative: nginx and certbot

Save this as `/etc/nginx/sites-available/holy`:

```nginx
server {
	listen 80;
	server_name holy.example.com;

	location / {
		proxy_pass http://127.0.0.1:8080;
		proxy_http_version 1.1;
		proxy_set_header Upgrade $http_upgrade;
		proxy_set_header Connection "upgrade";
		proxy_set_header Host $host;
		proxy_set_header X-Real-IP $remote_addr;
		proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;
		proxy_set_header X-Forwarded-Proto $scheme;
		proxy_read_timeout 3600s;
	}
}
```

```sh
sudo apt install -y nginx certbot python3-certbot-nginx
sudo ln -s /etc/nginx/sites-available/holy /etc/nginx/sites-enabled/
sudo nginx -t && sudo systemctl reload nginx
sudo certbot --nginx -d holy.example.com
```

certbot adds the HTTPS server block and renews the certificate on a timer.
Without the `Upgrade` and `Connection` headers, wisp's WebSocket fails and no
proxied site loads.

## <img src="docs/config.gif" alt="Configuration" height="80px">

The server reads `./config/config.js`. Every option is described in
[./config/config.example.js](./config/config.example.js). The build reads it
too (`mainWebsite` becomes the site URL), so after a change run
`npm run build && pm2 restart holy`.

## <img src="docs/struct.gif" alt="Project Structure" height="80px">

Within the boundaries of your Astro enterprise, you'll unveil the succeeding unambiguous hierarchical construct:

```text
/
├── public/
├── sdk/
│   └── src/
├── src/
│   └── pages/
│       └── index.astro
└── package.json
```

Astro utilizes `.astro` or `.md` documents located in the `src/pages/` division. Each file is propagated as a route subject to its filenomenclature.

The `src/components/` section holds no particular status, yet we find it a conducive locus for any Astro constituents.

All static facets, such as metamorphic representations, can be allocated in the `public/` regiment.

## SDK

The project now includes a server-only SDK package at [`./sdk/`](./sdk/) and browser bootstrap routing through `/cdn/index.js`.

See [`./docs/sdk.md`](./docs/sdk.md) for:

- server usage with `createHUServerClient()`
- router mounting with `createHURouter()`
- browser usage with `HU`
- query examples
- release and packaging checks

Additional docs:

- [`./docs/sdk-astro-example.md`](./docs/sdk-astro-example.md)
- [`./docs/website2-migration.md`](./docs/website2-migration.md)

## <img src="docs/cmds.gif" alt="Commands" height="80px">

Execute all commands from the root of the project, employing a terminal:

| Directive                 | Implementation                                           |
| :------------------------ | :------------------------------------------------------- |
| `npm install`             | Installs dependencies                                    |
| `npm start`               | Starts Holy Unblocker                                    |
| `npm run dev`             | Initialize local dev server at `localhost:4321`          |
| `npm run build`           | Construct productive site to `./dist/` and build the SDK |
| `npm run build:sdk`       | Build the SDK package into `./sdk/dist/`                 |
| `npm run preview`         | Localize preview of your build                           |
| `npm run astro ...`       | Apply CLI directives like `astro add`, `astro audit`     |
| `npm run astro -- --help` | Assistance for Astro CLI operations                      |

## <img src="docs/acc.gif" alt="Account System" height="80px">

The first account created will be given admin for convenience. You can change `theatre.adminSignupEnabled` to false in the config.

## <img src="docs/admin.gif" alt="Admin Stuff" height="80px">

You can hop on the admin panel at http://localhost:8080/admin/ or press the invisible admin panel icon in the navbar. It's to the left of the GitHub repository button.

If your games list looks dull then you can grab a copy of the database from https://github.com/holy-unblocker/theatre/raw/refs/heads/master/games.json and import it into the panel.

<img src="docs/admin.jpg" width="142" height="69">

## SVG formatting guide

im writing this here because I look crazy for updating like 30 svgs in one commit

- keep `style=` attributes
- NO BLOAT:

  - all icons in `./src/icons/
  - no CSS `class=` attributes
  - no inkscape bloat:
    - any inkscape:data tags
    - no JS `id=` attributes

- try to use <defs> if your code is high performance (eg. theatre search results, proxy omnibox search results)
- ALWAYS SET `fill="none"` SO THE SVG DOESN'T LOAD UNTIL THE CSS IS READY

  - if the file is meant to be a standalone .svg (eg. in [./public/](./public/)):

    - set `xmlns`: `xmlns="http://www.w3.org/2000/svg"`
    - add the `<?xml` thing: `<?xml version="1.0" encoding="UTF-8" standalone="no"?>`

  - otherwise, DO NOT ADD THE ABOVE, IT IS USELESS IF THE ICON IS EMBEDDED ON THE PAGE

  - `root.css` sets the fill to currentColor
  - the only exception to this is [./src/icons/ultraviolet.svg](./src/icons/ultraviolet.svg) and [./src/icons/scramjet.svg](./src/icons/scramjet.svg)
  - the Ultraviolet/Scramjet SVG with colors doesn't exist anywhere else (yet?)
    - I made the svgs btw
