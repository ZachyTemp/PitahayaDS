import assert from "node:assert/strict";
import { test } from "node:test";
import { lifetimeMs, roomAction } from "../src/rooms.mjs";

const host = { address: "1.1.1.1", port: 21356, token: "ab".repeat(32) };
const guest = { address: "8.8.8.8", port: 21357, token: "cd".repeat(32) };

function memoryStore() {
  const rows = new Map();
  return {
    async get(id) { return rows.get(id); },
    async insertOrRead(row) {
      if (!rows.has(row._id)) rows.set(row._id, row);
      return rows.get(row._id);
    },
    async remove(id) { rows.delete(id); },
    async updatePeer(row, peer) {
      rows.set(row._id, { ...row, payload: { ...row.payload, peer } });
    },
    async prune(now) {
      for (const row of rows.values()) if (row.expiresAt <= now) rows.delete(row._id);
    },
    rows,
  };
}

test("host and guest see only the endpoints they need; close cleans both rows", async () => {
  const store = memoryStore();
  const room = await roomAction(store, "create", host, 1);
  assert.deepEqual(await roomAction(store, "create", host, 2), room);
  assert.equal(room.expiresAtMillis, 1 + lifetimeMs);
  assert.deepEqual(Object.keys(room).sort(), ["address", "code", "expiresAtMillis", "port"]);
  const admin = { code: room.code, token: host.token };
  assert.deepEqual(await roomAction(store, "poll", admin, 3), { peer: null });
  const join = { ...guest, code: room.code };
  assert.deepEqual(await roomAction(store, "join", join, 4), room);
  assert.deepEqual(await roomAction(store, "join", join, 4), room);
  const impostor = { ...join, token: "ef".repeat(32) };
  await assert.rejects(roomAction(store, "join", impostor, 4), { roomStatus: 409 });
  for (const action of ["poll", "close"]) {
    await assert.rejects(roomAction(store, action, join, 4), { roomStatus: 403 });
  }
  assert.deepEqual(await roomAction(store, "poll", admin, 5), { peer: { address: guest.address, port: guest.port } });
  assert.deepEqual(await roomAction(store, "join", { ...join, port: 53535 }, 5), room);
  assert.deepEqual(await roomAction(store, "poll", admin, 5), { peer: { address: guest.address, port: 53535 } });
  assert.deepEqual(await roomAction(store, "close", admin, 6), { closed: true });
  assert.equal(store.rows.size, 0);
  await assert.rejects(roomAction(store, "join", join, 7), { roomStatus: 404 });
});

test("parallel guest claims are exclusive and expired rooms reject joins", async () => {
  const store = memoryStore();
  const { code } = await roomAction(store, "create", host, 0);
  const both = await Promise.allSettled([guest.token, "fe".repeat(32)].map(token =>
    roomAction(store, "join", { code, token }, 1)));
  assert.equal(both.filter(result => result.status === "fulfilled").length, 1);
  assert.equal(both.find(result => result.status === "rejected").reason.roomStatus, 409);
  await assert.rejects(roomAction(store, "join", { code, ...guest }, lifetimeMs), { roomStatus: 404 });
  await roomAction(store, "create", { ...host, token: "aa".repeat(32) }, lifetimeMs + 1);
  assert.equal(store.rows.size, 1);
});

test("private, special-use, malformed and invalid endpoints are rejected", async () => {
  const store = memoryStore();
  for (const address of ["localhost", "192.168.1.8", "127.1.2.3", "224.1.1.1", "010.1.1.1", "203.0.113.8"]) {
    await assert.rejects(roomAction(store, "create", { ...host, address }), { roomStatus: 400 });
  }
  for (const port of [0, -1, 65536, 1.25, "21356"]) {
    await assert.rejects(roomAction(store, "create", { ...host, port }), { roomStatus: 400 });
  }
});

test("word rooms use six letters and issue a separate peer credential", async () => {
  const store = memoryStore();
  const room = await roomAction(store, "create", { ...host, wordCode: true }, 1);
  assert.match(room.code, /^[A-Z]{6}$/);
  assert.match(room.peerKey, /^[a-f0-9]{64}$/);
  assert.notEqual(room.peerKey, store.rows.get(room.code).payload.hash);
  assert.deepEqual(await roomAction(store, "create", { ...host, wordCode: true }, 2), room);
  assert.deepEqual(await roomAction(store, "join", { ...guest, code: room.code }, 3), room);
  assert.deepEqual(await roomAction(store, "poll", { token: host.token, code: room.code }, 4), {
    peer: { address: guest.address, port: guest.port },
  });
});
