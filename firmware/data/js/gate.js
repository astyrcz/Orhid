(() => {
  "use strict";
  const KEY = "orhid-token";
  // Saved by versions up to 1.3.62, when this was called RemoteHID.
  try {
    for (const old of Object.keys(localStorage).filter((k) => k.startsWith("remotehid-"))) {
      const key = old.replace("remotehid-", "orhid-");
      if (localStorage.getItem(key) === null) localStorage.setItem(key, localStorage.getItem(old));
      localStorage.removeItem(old);
    }
  } catch {}
  let token = "";
  try { token = localStorage.getItem(KEY) || sessionStorage.getItem(KEY) || ""; } catch {}
  try { if (token) { localStorage.setItem(KEY, token); sessionStorage.removeItem(KEY); } } catch {}

  let socket = null;
  let authed = false;
  let reconnectTimer = 0;
  let pingTimer = 0;
  let queue = [];
  let replaced = false;
  let resuming = false;
  let pending = null;
  let pendingResolve = null;
  const keyScratchA = new Uint8Array(4);
  const keyScratchB = new Uint8Array(4);
  let keyScratchFlip = 0;
  const mouseScratch = new Uint8Array(8);
  const mouseView = new DataView(mouseScratch.buffer);
  const releaseScratch = new Uint8Array([3]);
  const pingScratch = new Uint8Array([4]);

  function setSecret(value) {
    token = (value || "").trim();
    try {
      if (token) localStorage.setItem(KEY, token);
      else localStorage.removeItem(KEY);
      sessionStorage.removeItem(KEY);
    } catch {}
  }

  let onLink = () => {};
  let link = "wait";
  function setLink(next) { link = next; onLink(next); }

  function dialog() {
    let root = document.getElementById("signin");
    if (root) return root;
    root = document.createElement("div");
    root.id = "signin";
    root.hidden = true;
    root.innerHTML = '<form><img src="/icon.png" width="72" height="72" alt=""><h2>Sign in to Orhid</h2><p>Enter your app password, or the token from the serial console on a new device.</p><input id="signinInput" type="password" autocomplete="current-password" aria-label="App password"><button class="btn primary">Sign in</button><p id="signinMessage" class="msg error" role="alert"></p></form>';
    document.body.appendChild(root);
    root.querySelector("form").addEventListener("submit", (event) => {
      event.preventDefault();
      const input = root.querySelector("#signinInput");
      const value = input.value.trim();
      if (value.length < 8) {
        root.querySelector("#signinMessage").textContent = "Passwords have at least 8 characters.";
        return;
      }
      setSecret(value);
      input.blur();
      root.hidden = true;
      root.querySelector("#signinMessage").textContent = "";
      const resolve = pendingResolve;
      pending = null;
      pendingResolve = null;
      if (resolve) resolve();
      connect();
    });
    return root;
  }

  function promptToken() {
    const root = dialog();
    if (root.hidden) {
      root.hidden = false;
      const input = root.querySelector("#signinInput");
      input.value = "";
      input.focus();
    }
    setLink("signin");
    if (!pending) pending = new Promise((resolve) => { pendingResolve = resolve; });
    return pending;
  }

  function clearToken() {
    setSecret("");
  }

  async function api(path, options = {}) {
    while (true) {
      if (!token) await promptToken();
      const headers = new Headers(options.headers || {});
      headers.set("Authorization", "Bearer " + token);
      const response = await fetch(path, Object.assign({}, options, { headers, cache: "no-store" }));
      if (response.status !== 401 && response.status !== 429) return response;
      clearToken();
      const message = dialog().querySelector("#signinMessage");
      message.textContent = response.status === 429 ? "Too many attempts. Wait 30 seconds and try again." : "That password was rejected.";
    }
  }

  function stopPing() {
    clearInterval(pingTimer);
    pingTimer = 0;
  }

  function startPing() {
    stopPing();
    pingTimer = setInterval(() => sendRaw(pingScratch), 1000);
  }

  function canSend() {
    return socket && authed && socket.readyState === WebSocket.OPEN;
  }

  function flush() {
    if (!canSend()) return;
    while (queue.length && canSend()) socket.send(queue.shift());
  }

  function hidPost(path, payload) {
    if (!token) return;
    fetch(path, {
      method: "POST",
      cache: "no-store",
      headers: {
        Authorization: "Bearer " + token,
        "Content-Type": "application/json"
      },
      body: JSON.stringify(payload)
    }).catch(() => {});
  }

  function sendRaw(buffer) {
    if (canSend()) {
      socket.send(buffer instanceof Uint8Array ? buffer.slice() : buffer);
      return;
    }
    if (buffer === pingScratch) return;
    if (replaced) {
      // Another browser has control. Real input here takes it back; a release from
      // this page losing focus must not.
      if (buffer === releaseScratch) return;
      replaced = false;
      resuming = true;
      showReplaced(false);
    }
    connect();
    if (resuming && buffer instanceof Uint8Array) {
      if (queue.length >= 64) queue.shift();
      queue.push(buffer.slice());
      return;
    }
    if (buffer && buffer.length) {
      if (buffer[0] === 1 && buffer.length >= 4) {
        hidPost("/api/hid/key", { type: "key", action: buffer[1] ? "press" : "release", modifier: buffer[2], keycode: buffer[3] });
        return;
      }
      if (buffer[0] === 2 && buffer.length >= 7) {
        const view = new DataView(buffer.buffer, buffer.byteOffset, buffer.byteLength);
        hidPost("/api/hid/mouse", { type: "mouse", buttons: buffer[1], dx: view.getInt16(2, true), dy: view.getInt16(4, true), wheel: view.getInt8(6), pan: buffer.length >= 8 ? view.getInt8(7) : 0 });
        return;
      }
      if (buffer[0] === 3) {
        hidPost("/api/hid/release", { type: "release" });
        return;
      }
    }
    if (typeof buffer === "string") return;
    if (queue.length >= 64) queue.shift();
    queue.push(buffer.slice());
  }

  function sendKey(down, modifier, keycode) {
    const buf = (keyScratchFlip ^= 1) ? keyScratchA : keyScratchB;
    buf[0] = 1;
    buf[1] = down ? 1 : 0;
    buf[2] = modifier & 255;
    buf[3] = keycode & 255;
    if (canSend()) socket.send(buf.slice());
    else sendRaw(buf);
  }

  function encode(payload) {
    if (!payload || typeof payload !== "object") return null;
    if (payload.type === "key") {
      keyScratchA[0] = 1;
      keyScratchA[1] = payload.action === "press" ? 1 : 0;
      keyScratchA[2] = payload.modifier & 255;
      keyScratchA[3] = payload.keycode & 255;
      return keyScratchA;
    }
    if (payload.type === "mouse") {
      mouseScratch[0] = 2;
      mouseScratch[1] = payload.buttons & 255;
      mouseView.setInt16(2, payload.dx | 0, true);
      mouseView.setInt16(4, payload.dy | 0, true);
      mouseView.setInt8(6, payload.wheel | 0);
      mouseView.setInt8(7, payload.pan | 0);
      return mouseScratch;
    }
    if (payload.type === "release") return releaseScratch;
    if (payload.type === "ping") return pingScratch;
    return JSON.stringify(payload);
  }

  function sendHid(payload) {
    const encoded = encode(payload);
    if (encoded == null) return;
    sendRaw(encoded);
  }

  // Types a text on the controlled computer. The device types from its own buffer and reports
  // how far it is; this keeps the buffer filled. keys holds [modifier, code] pairs.
  const TEXT_AHEAD = 1500, TEXT_CHUNK = 200;
  let textJob = null, textId = 0;
  function endText(error) {
    const job = textJob;
    if (!job) return;
    textJob = null;
    clearTimeout(job.timer);
    if (job.begun && canSend()) socket.send(new Uint8Array([7]));
    job.done(error || "", job.typed);
  }
  function feedText() {
    const job = textJob, total = job.keys.length / 2;
    while (job.sent < total && job.sent - job.typed < TEXT_AHEAD) {
      const end = Math.min(total, job.sent + TEXT_CHUNK);
      const frame = new Uint8Array(2 + (end - job.sent) * 2);
      frame[0] = 5;
      frame[1] = job.id;
      frame.set(job.keys.subarray(job.sent * 2, end * 2), 2);
      socket.send(frame);
      job.sent = end;
    }
  }
  // Coming back from another app, a phone often has no connection, or one that only looks alive.
  // Nothing is typed until the device has answered, so trying again is safe up to then.
  function beginText() {
    const job = textJob;
    clearTimeout(job.timer);
    if (Date.now() > job.giveUp) { endText("Could not reach the device."); return; }
    if (canSend()) {
      socket.send(new Uint8Array([6, job.id, job.gap]));
      job.begun = true;
      job.timer = setTimeout(() => { dropSocket(); beginText(); }, 2000);
    } else {
      connect();
      job.timer = setTimeout(beginText, 100);
    }
  }
  function dropSocket() {
    const dead = socket;
    socket = null;
    authed = false;
    stopPing();
    if (dead) try { dead.close(); } catch {}
  }
  function typeText(keys, gap, progress, done) {
    if (textJob) endText("Stopped.");
    if (replaced) { replaced = false; showReplaced(false); }
    textId = (textId + 1) & 255;
    textJob = { keys, gap, id: textId, sent: 0, typed: 0, begun: false, answered: false, timer: 0, giveUp: Date.now() + 12000, progress, done };
    beginText();
  }
  function onTyped(message) {
    const job = textJob;
    if (!job || message.id !== job.id) return;
    // Only progress counts as an answer.
    if (job.answered && message.count === job.typed && !message.failed) return;
    clearTimeout(job.timer);
    job.answered = true;
    job.typed = message.count;
    if (message.failed) { endText("The computer stopped accepting keys."); return; }
    if (message.count) job.progress(message.count);
    if (message.count * 2 >= job.keys.length) { endText(); return; }
    job.timer = setTimeout(() => { endText("The device stopped answering."); dropSocket(); connect(); }, 5000);
    feedText();
  }

  function showReplaced(on) {
    let note = document.getElementById("replacedNotice");
    if (!note) {
      if (!on) return;
      note = document.createElement("button");
      note.id = "replacedNotice";
      note.type = "button";
      note.className = "btn primary";
      note.textContent = "Another browser has control. Tap to take it back.";
      note.addEventListener("click", () => { replaced = false; showReplaced(false); connect(); });
      document.body.appendChild(note);
    }
    note.hidden = !on;
  }

  // Physical keyboard capture, shared by every page.
  function createKeyCapture({ MOD, state, press, release, highlight }) {
    const mac = /Mac|iPhone|iPad/.test(navigator.platform || "");
    const isMeta = (code) => code === "MetaLeft" || code === "MetaRight";
    const lit = new Set();
    const held = new Set();
    // macOS browsers send no keyup for a key released while Command is held.
    function dropUnreported() {
      for (const code of [...held]) if (!MOD[code]) { held.delete(code); release(code); }
      for (const code of [...lit]) if (!MOD[code]) { lit.delete(code); highlight(code, false); }
    }
    return {
      down(e, capture) {
        const code = e.code;
        lit.add(code);
        highlight(code, true);
        if (!capture) return;
        e.preventDefault();
        if (e.repeat) return;
        if (mac && isMeta(code)) dropUnreported();
        press(code);
        if (mac && e.metaKey && !MOD[code]) release(code);
        else held.add(code);
      },
      up(e, capture) {
        const code = e.code;
        if (capture) { e.preventDefault(); held.delete(code); release(code); }
        lit.delete(code);
        highlight(code, false);
        if (mac && isMeta(code)) dropUnreported();
      }
    };
  }

  function connect() {
    if (!token) return;
    if (socket && (socket.readyState === WebSocket.OPEN || socket.readyState === WebSocket.CONNECTING)) return;
    const scheme = location.protocol === "https:" ? "wss://" : "ws://";
    const next = new WebSocket(scheme + location.host + "/ws/hid");
    next.binaryType = "arraybuffer";
    socket = next;
    authed = false;
    next.addEventListener("open", () => next.send(JSON.stringify({ type: "auth", token, password: token })));
    next.addEventListener("message", (event) => {
      if (typeof event.data !== "string") return;
      let message = null;
      try { message = JSON.parse(event.data); } catch { return; }
      if (message && message.type === "typed" && socket === next) { onTyped(message); return; }
      if (message && message.type === "auth" && message.ok) {
        if (socket !== next) return;
        authed = true;
        resuming = false;
        showReplaced(false);
        setLink("on");
        flush();
        startPing();
      }
    });
    next.addEventListener("close", (event) => {
      if (socket !== next) return;
      socket = null;
      authed = false;
      resuming = false;
      queue = [];
      stopPing();
      if (textJob && textJob.answered) endText("The connection was lost.");
      clearTimeout(reconnectTimer);
      if (event.code === 4000) {
        // Reconnecting by itself would take control straight back, and the two
        // browsers would swap it forever.
        replaced = true;
        setLink("replaced");
        showReplaced(true);
        return;
      }
      if (event.code === 4001 || event.code === 1008) {
        clearToken();
        promptToken();
        return;
      }
      setLink("off");
      const delay = event.code === 1013 ? 30000 : 250;
      reconnectTimer = setTimeout(connect, delay);
    });
    next.addEventListener("error", () => { try { next.close(); } catch {} });
  }

  function upload(path, file, onProgress) {
    return new Promise((resolve, reject) => {
      const send = () => {
        const xhr = new XMLHttpRequest();
        xhr.open("POST", path);
        xhr.setRequestHeader("Authorization", "Bearer " + token);
        xhr.upload.onprogress = (event) => {
          if (event.lengthComputable && onProgress) onProgress(event.loaded / event.total);
        };
        xhr.onload = () => resolve(xhr);
        xhr.onerror = () => reject(new Error("Upload failed. If the device rebooted, reconnect to the access point and refresh."));
        const form = new FormData();
        form.append("update", file, file.name);
        xhr.send(form);
      };
      if (token) send();
      else promptToken().then(send);
    });
  }

  window.Orhid = {
    onLink(handler) { onLink = handler; handler(link); },
    typeText, stopText: () => endText("Stopped."),
    api, sendHid, sendKey, promptToken, setSecret, upload, createKeyCapture
  };
  if (token) connect();
  else promptToken();
})();
