# Sign-in server

A headset cannot carry the Google client secret. This server receives the two sign-in requests of the mod, adds the client id and secret, forwards them to Google and returns the answer unchanged.

- Only `POST /device/code` (scope `youtube`) and `POST /token` (device code and refresh token). Everything else is refused.
- It stores nothing and never logs requests or answers.
- Rate limited per address and overall; bounded memory.
- A static Go binary on `scratch`: a 9 MB image that used about 3 MB of RAM idle and 9 MB under a burst of 400 requests.

## Run it

The image is built by GitHub Actions: `ghcr.io/indibeningi/quest-broadcast-login:latest` (amd64 and arm64).

1. Put your OAuth client (type *TVs and Limited Input devices*) in a `.env` file, see [.env.example](.env.example). From the JSON that Google Cloud downloads, without showing the secret:

   ```powershell
   pwsh ./make-env.ps1 -Client path/to/client_secret.json
   ```

2. Start it with [compose.yaml](compose.yaml) next to the `.env`:

   ```powershell
   docker compose up -d
   ```

   Or with a single command:

   ```powershell
   docker run -d --name quest-broadcast-login --restart unless-stopped --env-file .env -p 127.0.0.1:8787:8080 --read-only --cap-drop ALL --security-opt no-new-privileges --memory 32m --label com.centurylinklabs.watchtower.enable=true ghcr.io/indibeningi/quest-broadcast-login:latest
   ```

3. Publish port 8787 **with HTTPS** through your reverse proxy or tunnel. Tell it which header carries the visitor's address (`CLIENT_IP_HEADER`, default `CF-Connecting-IP`); the proxy must overwrite it.
4. Check that `https://your-name/healthz` answers `ok`.

The mod finds the server in [`quest-broadcast/login-server.txt`](https://indibeningi.github.io/BSQuestMods/quest-broadcast/login-server.txt), published from the `gh-pages` branch: one line with the `https://` address. Moving the server only needs that line changed. A headset remembers the address it signed in with.

## Test

```sh
go test ./...
```
