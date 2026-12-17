# Vey services

Native C11 microservices behind the Vey player, built on `vey-fw`, `fast-tube` and `vey-lrc`.

| Service | Default port | Role |
| --- | --- | --- |
| `svc-gateway` | 4173 | Single ingress: proxies to the services and the cloud backend, serves the web shell |
| `svc-lyrics` | 4174 | Lyrics resolve/enrich/validate/compare and the provider catalog |
| `svc-ytm` | 4175 | YouTube Music search/match/browse, audio download, video resolve |
| `svc-library` | 4176 | Local library: tracks, favorites, playlists, blob storage |

## Endpoints

- `svc-gateway`: `/health`; `/api/lyrics/*` -> lyrics; `/api/search|match|browse|home|audio/*|video` -> ytm; `/api/library/*` -> library; `/api/account|oauth|catalog/*` -> cloud; everything else serves `web/`.
- `svc-lyrics`: `/health`, `/api/lyrics/providers`, `POST /api/lyrics`, `POST /api/lyrics/enrich`, `POST /api/lyrics/validate`, `GET /api/lyrics/compare?ids=...&album=...`.
- `svc-ytm`: `/health`, `GET /api/search?q=&limit=`, `GET /api/match?q=`, `GET /api/browse`, `GET /api/audio/:id`, `POST /api/video`.
- `svc-library`: `/health`, `GET|POST /api/library/tracks`, `GET /api/library/favorites`, `POST /api/library/favorites/:id`, `GET|POST /api/library/playlists`, `GET /api/library/playlists/:id`, `POST /api/library/playlists/:id/tracks`, `POST /api/library/playlists/:id/remove`, `GET|PUT|POST /api/storage/<key>` (Range-capable).

## Build

Built as part of the Vey C workspace:

```sh
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release
```
