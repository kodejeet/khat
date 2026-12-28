import http from "node:http";
import crypto from "node:crypto";

const args = new Set(process.argv.slice(2));
const devLoopback = args.has("--dev-loopback");
const port = Number(process.env.PORT || (devLoopback ? 8787 : 8080));
const host = devLoopback ? "127.0.0.1" : (process.env.HOST || "0.0.0.0");
const watchTopic = process.env.KHAT_WATCH_TOPIC || "projects/khat-prod/topics/gmail-events";
const oauthAudience = process.env.KHAT_OAUTH_CLIENT_ID || "";
const pubsubAudience = process.env.KHAT_PUBSUB_AUDIENCE || "";
const pubsubServiceEmail = process.env.KHAT_PUBSUB_SA_EMAIL || "";
const sessionSecret = process.env.KHAT_SESSION_SECRET || crypto.randomBytes(32).toString("hex");
const sessionTtlSec = 3600;
const maxBodyBytes = 64 * 1024;
const keepaliveMs = 25000;

/** @type {Map<string, Set<http.ServerResponse>>} */
const streams = new Map();

function emailKey(email) {
  return crypto.createHash("sha256").update(email.trim().toLowerCase()).digest("hex");
}

function signSession(key, exp) {
  const payload = Buffer.from(JSON.stringify({ k: key, e: exp })).toString("base64url");
  const sig = crypto.createHmac("sha256", sessionSecret).update(payload).digest("base64url");
  return `${payload}.${sig}`;
}

function verifySession(token) {
  const parts = String(token || "").split(".");
  if (parts.length !== 2) return null;
  const expected = crypto.createHmac("sha256", sessionSecret).update(parts[0]).digest();
  const actual = Buffer.from(parts[1], "base64url");
  if (actual.length !== expected.length || !crypto.timingSafeEqual(actual, expected)) return null;
  try {
    const parsed = JSON.parse(Buffer.from(parts[0], "base64url").toString("utf8"));
    if (!parsed || typeof parsed.k !== "string" || typeof parsed.e !== "number") return null;
    if (Date.now() / 1000 >= parsed.e) return null;
    return parsed.k;
  } catch {
    return null;
  }
}

async function readJson(req) {
  let size = 0;
  const chunks = [];
  for await (const chunk of req) {
    size += chunk.length;
    if (size > maxBodyBytes) throw new Error("body_too_large");
    chunks.push(chunk);
  }
  return JSON.parse(Buffer.concat(chunks).toString("utf8"));
}

async function verifyGoogleIdToken(idToken) {
  if (devLoopback) {
    // Strictly local loopback testing mode accepts "dev:<email>".
    if (typeof idToken === "string" && idToken.startsWith("dev:")) {
      const email = idToken.slice(4).trim().toLowerCase();
      if (email.includes("@")) return email;
    }
    return null;
  }
  if (!oauthAudience || typeof idToken !== "string" || idToken.length < 20) return null;
  const url = `https://oauth2.googleapis.com/tokeninfo?id_token=${encodeURIComponent(idToken)}`;
  const res = await fetch(url, { signal: AbortSignal.timeout(5000) });
  if (!res.ok) return null;
  const info = await res.json();
  if (info.aud !== oauthAudience) return null;
  if (info.email_verified !== "true" && info.email_verified !== true) return null;
  return typeof info.email === "string" ? info.email.trim().toLowerCase() : null;
}

async function verifyPubSubPushAuth(req) {
  if (devLoopback) return true;
  const auth = req.headers.authorization || "";
  if (!auth.startsWith("Bearer ") || !pubsubAudience) return false;
  const token = auth.slice(7);
  const url = `https://oauth2.googleapis.com/tokeninfo?id_token=${encodeURIComponent(token)}`;
  const res = await fetch(url, { signal: AbortSignal.timeout(5000) });
  if (!res.ok) return false;
  const info = await res.json();
  if (info.aud !== pubsubAudience) return false;
  if (pubsubServiceEmail && info.email !== pubsubServiceEmail) return false;
  return info.email_verified === "true" || info.email_verified === true;
}

function sendJson(res, status, obj) {
  const body = JSON.stringify(obj);
  res.writeHead(status, { "Content-Type": "application/json", "Content-Length": Buffer.byteLength(body) });
  res.end(body);
}

function broadcastMailboxHint(email, historyId) {
  const key = emailKey(email);
  const clients = streams.get(key);
  if (!clients || clients.size === 0) return 0;
  const frame = `event: mailbox\ndata: ${JSON.stringify({ emailAddress: email.trim().toLowerCase(), historyId: String(historyId) })}\n\n`;
  let delivered = 0;
  for (const res of clients) {
    try {
      res.write(frame);
      delivered++;
    } catch {
      clients.delete(res);
    }
  }
  return delivered;
}

const server = http.createServer(async (req, res) => {
  try {
    const url = new URL(req.url || "/", `http://${req.headers.host || "localhost"}`);
    if (req.method === "GET" && url.pathname === "/healthz") {
      return sendJson(res, 200, { ok: true, mode: devLoopback ? "dev-loopback" : "production" });
    }
    if (req.method === "GET" && url.pathname === "/v1/config") {
      return sendJson(res, 200, { watchTopic });
    }
    if (req.method === "POST" && url.pathname === "/v1/session") {
      const body = await readJson(req);
      const email = await verifyGoogleIdToken(body.idToken);
      if (!email) return sendJson(res, 401, { error: "invalid_id_token" });
      if (typeof body.email === "string" && body.email.trim().toLowerCase() !== email) {
        return sendJson(res, 403, { error: "email_mismatch" });
      }
      const exp = Math.floor(Date.now() / 1000) + sessionTtlSec;
      return sendJson(res, 200, {
        sessionToken: signSession(emailKey(email), exp),
        expiresIn: sessionTtlSec,
        watchTopic,
      });
    }
    if (req.method === "GET" && url.pathname === "/v1/stream") {
      const auth = req.headers.authorization || "";
      const key = auth.startsWith("Bearer ") ? verifySession(auth.slice(7)) : null;
      if (!key) return sendJson(res, 401, { error: "unauthorized" });
      res.writeHead(200, {
        "Content-Type": "text/event-stream",
        "Cache-Control": "no-cache, no-transform",
        Connection: "keep-alive",
      });
      res.write("event: ready\ndata: {}\n\n");
      let set = streams.get(key);
      if (!set) {
        set = new Set();
        streams.set(key, set);
      }
      set.add(res);
      const timer = setInterval(() => {
        try {
          res.write(": keepalive\n\n");
        } catch {
          clearInterval(timer);
        }
      }, keepaliveMs);
      req.on("close", () => {
        clearInterval(timer);
        set.delete(res);
        if (set.size === 0) streams.delete(key);
      });
      return;
    }
    if (req.method === "POST" && url.pathname === "/pubsub/push") {
      if (!(await verifyPubSubPushAuth(req))) {
        return sendJson(res, 401, { error: "unauthorized" });
      }
      const envelope = await readJson(req);
      const encoded = envelope?.message?.data;
      if (typeof encoded !== "string") return sendJson(res, 400, { error: "missing_data" });
      const payload = JSON.parse(Buffer.from(encoded, "base64").toString("utf8"));
      if (typeof payload.emailAddress !== "string" || !payload.historyId) {
        return sendJson(res, 400, { error: "invalid_payload" });
      }
      const delivered = broadcastMailboxHint(payload.emailAddress, payload.historyId);
      res.writeHead(devLoopback ? 200 : 204, { "Content-Type": "application/json" });
      res.end(devLoopback ? JSON.stringify({ delivered }) : "");
      return;
    }
    sendJson(res, 404, { error: "not_found" });
  } catch (err) {
    sendJson(res, 400, { error: err instanceof Error ? err.message : "bad_request" });
  }
});

server.listen(port, host, () => {
  console.log(`khat-push relay listening on http://${host}:${port} (devLoopback=${devLoopback})`);
});
