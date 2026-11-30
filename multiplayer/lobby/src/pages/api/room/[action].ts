import type { APIRoute } from "astro";
import { auth } from "@wix/essentials";
import { items } from "@wix/data";
import { roomAction } from "../../../rooms.mjs";

export const prerender = false;
const collection = "PitahayaSignals";
const get = auth.elevate(items.get);
const insert = auth.elevate(items.insert);
const update = auth.elevate(items.update);
const remove = auth.elevate(items.remove);
const query = auth.elevate(items.query);

async function getRow(id: string) {
  return await get(collection, id, { consistentRead: true });
}

async function removeRow(id: string) {
  try {
    await remove(collection, id);
  } catch (error) {
    // Concurrent closes or cleanups may both act on the same expired record.
    if (await getRow(id)) throw error;
  }
}

const store = {
  get: getRow,
  async insertOrRead(row: { _id: string; expiresAt: number; payload: Record<string, unknown> }) {
    try {
      return await insert(collection, { ...row, title: row._id });
    } catch (error) {
      const existing = await getRow(row._id);
      if (existing) return existing;
      throw error;
    }
  },
  async updatePeer(row: { _id: string; expiresAt: number; payload: Record<string, unknown> }, peer: unknown) {
    await update(collection, { ...row, payload: { ...row.payload, peer } });
  },
  remove: removeRow,
  async prune(now: number) {
    const expired = await query(collection).lt("expiresAt", now).limit(12).find({ consistentRead: true });
    await Promise.all(expired.items.map(row => removeRow(row._id)));
  },
};

function reply(value: unknown, status: number) {
  return new Response(JSON.stringify(value), { status, headers: {
    "Content-Type": "application/json", "Cache-Control": "no-store",
  }});
}

export const POST: APIRoute = async ({request, params}) => {
  const type = request.headers.get("content-type")?.split(";")[0].trim().toLowerCase();
  if (type !== "application/json") return reply({ error: "Send application/json" }, 415);
  const reader = request.body?.getReader();
  if (!reader) return reply({ error: "Empty request" }, 400);
  const chunks: Uint8Array[] = [];
  let length = 0;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    length += value.byteLength;
    if (length > 1024) {
      await reader.cancel();
      return reply({ error: "Request too large" }, 413);
    }
    chunks.push(value);
  }
  const decoder = new TextDecoder();
  let body;
  try {
    body = JSON.parse(chunks.map(chunk => decoder.decode(chunk, {stream:true})).join("") + decoder.decode());
  } catch { return reply({ error: "Invalid JSON" }, 400); }
  try {
    return reply(await roomAction(store, params.action, body), 200);
  } catch (error: any) {
    if ([400,403,404,409].includes(error.roomStatus)) return reply({error:error.message}, error.roomStatus);
    // Keep platform errors and stored network coordinates out of public responses.
    console.warn("Room storage operation failed", params.action, error?.details?.applicationError?.code || error?.code);
    return reply({error:"Room storage temporarily unavailable"}, 503);
  }
};
