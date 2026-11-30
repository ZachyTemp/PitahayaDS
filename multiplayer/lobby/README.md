# PitahayaDS room service

The Android app exchanges public IPv4/UDP endpoints over HTTPS. A randomly selected six-letter English word admits one guest in v1.2. Older clients can still request a 12-character room code. Word rooms use a separate, high-entropy credential for the direct connection. The host and guest each generate a 256-bit session credential on their device. The database retains a hash of each credential. Only the host may poll for the guest's endpoint or close the room.

All room operations stop accepting a room ten minutes after creation. Closing removes both records. New room creation also removes a bounded batch of expired records. A live DS connection runs directly between the devices and can continue after signaling expires.

## Running the service

The public deployment and its source repository belong to the dedicated PitahayaDS Multiplayer Wix site in `wix.config.json`. Set up a headless Wix site with the CMS installed to host another copy. Create the collection `PitahayaSignals` with `title` (Text), `payload` (Object) and `expiresAt` (Number). Give Admins exclusive read, insert, update and remove permissions. The server applies the room credential checks before sharing a peer address.

Use Node.js 24. Install the locked dependencies with `npm ci`, run `node --test test/rooms.test.mjs`, then run `npx astro build`. The build generates `.wix/` and `dist/` for Wix headless hosting. Keep local environment files and generated `.dev.vars` out of uploads. To point the Android fork at a different deployment, update the service URL in `OnlineRoomClient.kt`.

## HTTP API

Each route accepts a JSON object using `POST /api/room/{action}`.

| Action | Request fields | Successful result |
| --- | --- | --- |
| `create` | Host `token`, public `address`, UDP `port`, optional `wordCode` | `code`, `address`, `port`, `expiresAtMillis`, plus `peerKey` for word rooms |
| `join` | `code`, guest `token`, optional guest `address` and `port` | Same host room information |
| `poll` | `code`, host `token` | `peer` is null or an object with `address` and `port` |
| `close` | `code`, host `token` | `closed: true` |

Retry `create` and `join` using the same session credential. The guest may update its endpoint after reconnecting. Another guest attempting to claim the same room receives 409. A missing or expired room returns 404. The service supports IPv4. A directly reachable host port or compatible NATs are required for the UDP connection. The Wix service handles matchmaking only.
