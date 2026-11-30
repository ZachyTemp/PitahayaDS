// The store supports immutable inserts. Separate host and guest rows avoid lost updates.
export const lifetimeMs = 10 * 60 * 1000;
const alphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
const codePattern = /^(?:[A-HJ-NP-Z2-9]{12}|[A-Z]{6})$/;
const words = `ALMOND ANCHOR ANIMAL ANSWER ARCADE ARCTIC AUTUMN BAMBOO BANANA BASKET BEACON BEAVER
BREEZE BRIDGE BRIGHT BRONZE BUBBLE BUTTON CACTUS CAMERA CANDLE CANOES CANYON CARROT
CASTLE CEDARS CELLAR CEREAL CHERRY CHISEL CIRCLE CITRUS CLOUDS CLOVER COCOON COFFEE
COMETS COPPER CORALS COTTON CRAYON CYMBAL DESERT DOODLE DRAGON DUPLEX EAGLES EMBERS
ENGINE FALCON FEASTS FENNEL FIESTA FIGURE FINISH FLAMES FLAVOR FLOWER FOREST FOSSIL
FROSTY GALAXY GARDEN GARLIC GAZEBO GENTLE GINGER GOLDEN GRAPES GROOVE GUITAR HARBOR
HELPER HELMET HERALD HIKERS HOLLOW HORSES HUDDLE ICICLE INLETS ISLAND JACKET JASPER
JIGSAW JUNGLE KETTLE KITTEN LAGOON LAUREL LEAVES LEMONS LENTIL LETTER LICHEN LIGHTS
LILACS LIZARD LOCKER LOCUST MAGNET MAPLES MARBLE MARINA MARLIN MARSHY MATTER MEADOW
MELONS METEOR MINGLE MIRROR MOHAIR MONKEY MOSAIC MUSEUM NATURE NECTAR NEEDLE NESTLE
NOODLE NUGGET OCEANS OMELET ONIONS ORANGE ORCHID ORIOLE OTTERS OXYGEN OYSTER PAGODA
PARCEL PARROT PASTEL PEBBLE PENCIL PETALS PICKLE PICNIC PIGEON PINION PIRATE PLANET
PLANTS PLEASE PLUMES POCKET POLLEN PONIES POPLAR POTTED POWDER PRAISE PRINCE PRISMS
PUFFIN PUMICE PUPPET PUZZLE QUARTZ QUENCH QUIVER RABBIT RACERS RADISH RAISIN RAVENS
READER RECIPE RIBBON RIDGES ROBINS ROCKET ROOTED SADDLE SALMON SAVORY SCENIC SCROLL
SEASON SEEDER SESAME SHADOW SHAKER SHELLS SHERPA SIGNAL SILVER SKETCH SKYWAY SOCCER
SPICES SPIRAL SPRING SPROUT SPRUCE SQUARE STATUE STITCH STONES STREAM STRIPE SUMMER
SUMMIT SUNSET SURFER SWINGS TEMPLE THREAD TICKLE TIMBER TINKER TOMATO TOUCAN TOWERS
TRAVEL TRIADS TUNNEL TURTLE TWIGGY UPDATE VALLEY VELVET VIOLET VOYAGE WALNUT WANDER
WEAVER WHEELS WILLOW WINDOW WINTER WONDER WOODEN WREATH YELLOW YOGURT ZEBRAS`.split(/\s+/);
const secretPattern = /^[a-f0-9]{64}$/;

function fail(status, message) {
  const error = new Error(message);
  error.roomStatus = status;
  throw error;
}

function endpoint(address, port) {
  if (typeof address !== "string" || !Number.isInteger(port) || port < 1 || port > 65535) {
    fail(400, "Invalid UDP endpoint");
  }
  const parts = address.split(".").map(Number);
  if (parts.length !== 4 || parts.some(v => !Number.isInteger(v) || v < 0 || v > 255)
      || parts.join(".") !== address) fail(400, "Use a public IPv4 address");
  const [a,b,c] = parts;
  if (a === 0 || a === 10 || a === 127 || a >= 224 || (a === 100 && b >= 64 && b < 128)
      || (a === 169 && b === 254) || (a === 172 && b >= 16 && b < 32)
      || (a === 192 && (b === 168 || (b === 0 && (c === 0 || c === 2)) || (b === 88 && c === 99)))
      || (a === 198 && (b === 18 || b === 19 || (b === 51 && c === 100)))
      || (a === 203 && b === 0 && c === 113)) fail(400, "Use a public IPv4 address");
  return { address, port };
}

async function digest(secret) {
  if (typeof secret !== "string" || !secretPattern.test(secret)) fail(400, "Invalid session credential");
  return new Uint8Array(await crypto.subtle.digest("SHA-256",new TextEncoder().encode(secret)));
}

async function secretHash(secret) {
  return Array.from(await digest(secret), n => n.toString(16).padStart(2, "0")).join("");
}

function view(code, record) {
  const room = { code, address: record.payload.address, port: record.payload.port, expiresAtMillis: record.expiresAt };
  if (record.payload.peerKey) room.peerKey = record.payload.peerKey;
  return room;
}

export async function roomAction(store, action, body, now = Date.now()) {
  if (body === null || typeof body !== "object" || Array.isArray(body)) fail(400, "Expected a JSON object");
  if (action === "create") {
    const peer = endpoint(body.address, body.port);
    const bytes = await digest(body.token);
    const hash = await secretHash(body.token);
    if (body.wordCode === true) {
      const peerKey = await secretHash(hash);
      const start = new DataView(bytes.buffer).getUint32(0) % words.length;
      await store.prune(now);
      for (let i = 0; i < words.length; i++) {
        const code = words[(start + i) % words.length];
        const actual = await store.insertOrRead({ _id: code, expiresAt: now + lifetimeMs, payload: { ...peer, hash, peerKey } });
        if (actual.payload.hash === hash && actual.expiresAt > now) return view(code, actual);
      }
      fail(409, "All room codes are in use");
    }
    const code = Array.from(bytes.slice(0,12), n => alphabet[n & 31]).join("");
    // The room code comes from the host's randomly generated credential. Keep its full hash private.
    const row = { _id: code, expiresAt: now + lifetimeMs, payload: { ...peer, hash } };
    await store.prune(now);
    const actual = await store.insertOrRead(row);
    if (actual.payload.hash !== hash || actual.expiresAt <= now) fail(409, "Create a new room");
    return view(code, actual);
  }
  if (!["join", "poll", "close"].includes(action)) fail(404, "Unknown room operation");
  const { code } = body;
  if (typeof code !== "string" || !codePattern.test(code)) fail(400, "Invalid room code");
  const room = await store.get(code);
  if (!room || room.expiresAt <= now) fail(404, "Room expired or unavailable");
  const guestId = code + "-g";
  const hash = await secretHash(body.token);
  if (action === "join") {
    const peer = (body.address === undefined && body.port === undefined) ? null : endpoint(body.address,body.port);
    const guest = await store.insertOrRead({ _id: guestId, expiresAt: room.expiresAt, payload: { peer, hash } });
    if (guest.payload.hash !== hash) fail(409, "Room already has a guest");
    if (guest.payload.peer?.address !== peer?.address || guest.payload.peer?.port !== peer?.port) {
      // A second STUN negotiation can assign a different port to this same guest.
      await store.updatePeer(guest, peer);
    }
    // A host may have closed the room between the first read and insertion.
    if (!(await store.get(code))) {
      await store.remove(guestId);
      fail(404, "Room closed");
    }
    return view(code, room);
  }
  if (room.payload.hash !== hash) fail(403, "Host credential required");
  if (action === "poll") return { peer: (await store.get(guestId))?.payload.peer ?? null };
  await store.remove(code);
  await store.remove(guestId);
  return { closed: true };
}
