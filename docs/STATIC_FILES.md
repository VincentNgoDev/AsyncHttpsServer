# Static files

`serveStaticFile()` maps a request URL to a filesystem path and streams bounded chunks on the route worker. `streamFile()` sends a caller-selected filesystem path with bounded streaming and does not perform URL-to-filesystem mapping. It does not read the complete file into RAM. File reads and socket writes are synchronous and may occupy the worker up to the configured filesystem/HTTP timeout; do not place slow application work on a route callback.

The `StaticFileServer` example mounts LittleFS without formatting and maps URL prefix `/` to filesystem root `/www`, with `index.html` as the default document. It registers `/assets/*` separately and maps it to filesystem root `/assets`. The example data tree stages `data/www/index.html` and `data/assets/*`; the deterministic generator supplies HTML, CSS/JS, gzip and a 32 KiB file. The example uses separate cache policies and enables extensionless SPA fallback for web documents. Generate it with `python tests/make_littlefs_fixtures.py`. The example reports a mount failure and does not silently format user data.

The `Diagnostics` example additionally maps `/assets/*` into `/assets`. Its `data/assets/` directory is a small synthetic fixture. Keep static fixtures deterministic and free of private frontend data.

Set `chunkBytes`, `maxResponseBytes`, cache policy, validators, and SPA behavior deliberately. The chunk buffer is bounded per active route worker. Do not infer capacity or throughput from the example configuration. `Content-Encoding` and MIME behavior should be verified against the file being served.