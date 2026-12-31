// How each character is typed: a key, with Shift or right Alt when needed.
Orhid.CHARS = (() => {
  const CHAR_HID = {};
  "abcdefghijklmnopqrstuvwxyz".split("").forEach((c) => {
    CHAR_HID[c] = { code: "Key" + c.toUpperCase() };
    CHAR_HID[c.toUpperCase()] = { code: "Key" + c.toUpperCase(), shift: true };
  });
  Object.assign(CHAR_HID, {
    "1": { code: "Digit1" }, "!": { code: "Digit1", shift: true },
    "2": { code: "Digit2" }, "@": { code: "Digit2", shift: true },
    "3": { code: "Digit3" }, "#": { code: "Digit3", shift: true },
    "4": { code: "Digit4" }, "$": { code: "Digit4", shift: true },
    "5": { code: "Digit5" }, "%": { code: "Digit5", shift: true },
    "6": { code: "Digit6" }, "^": { code: "Digit6", shift: true },
    "7": { code: "Digit7" }, "&": { code: "Digit7", shift: true },
    "8": { code: "Digit8" }, "*": { code: "Digit8", shift: true },
    "9": { code: "Digit9" }, "(": { code: "Digit9", shift: true },
    "0": { code: "Digit0" }, ")": { code: "Digit0", shift: true },
    "-": { code: "Minus" }, "_": { code: "Minus", shift: true },
    "=": { code: "Equal" }, "+": { code: "Equal", shift: true },
    "[": { code: "BracketLeft" }, "{": { code: "BracketLeft", shift: true },
    "]": { code: "BracketRight" }, "}": { code: "BracketRight", shift: true },
    "\\": { code: "Backslash" }, "|": { code: "Backslash", shift: true },
    ";": { code: "Semicolon" }, ":": { code: "Semicolon", shift: true },
    "'": { code: "Quote" }, "\"": { code: "Quote", shift: true },
    "`": { code: "Backquote" }, "~": { code: "Backquote", shift: true },
    ",": { code: "Comma" }, "<": { code: "Comma", shift: true },
    ".": { code: "Period" }, ">": { code: "Period", shift: true },
    "/": { code: "Slash" }, "?": { code: "Slash", shift: true },
    " ": { code: "Space" }, "\n": { code: "Enter" }, "\r": { code: "Enter" }, "\t": { code: "Tab" }
  });
  // Polish letters: right Alt plus a letter, as on the "Polish (Programmers)" layout of
  // Windows and Linux and the "Polish" layout of macOS. The computer must use that layout.
  Object.entries({ "ą": "A", "ć": "C", "ę": "E", "ł": "L", "ń": "N", "ó": "O", "ś": "S", "ź": "X", "ż": "Z" }).forEach(([c, key]) => {
    CHAR_HID[c] = { code: "Key" + key, alt: true };
    CHAR_HID[c.toUpperCase()] = { code: "Key" + key, alt: true, shift: true };
  });
  return CHAR_HID;
})();

// Touch screens: trackpad, computer key strip and the system keyboard.
Orhid.attachNativeKeyboard = (ctx) => {
  "use strict";
  const { HID, MOD, state, press, release, toggleLatchedModifier, releaseLatchedModifiers, indexKeyElements, $, os, openPanel, pasteText } = ctx;
  const strip = $("strip"), input = $("nativeInput"), pad = $("trackpad"), root = document.documentElement, body = document.body;
  let active = false;
  let shape = "";

  const CHAR_HID = Orhid.CHARS;
  const SEED = "\u200b";
  const SPECIAL_KEYS = { Backspace: 1, Enter: 1, Tab: 1, Escape: 1, ArrowLeft: 1, ArrowRight: 1, ArrowUp: 1, ArrowDown: 1, Delete: 1 };
  let lastSpecialAt = -1000;

  function shiftHeld() {
    return ["ShiftLeft", "ShiftRight"].some((code) => state.pressed.has(code) || state.latchedModifiers.has(code));
  }
  // One key at a time. The device holds every key for at least 40 ms, so overlapping
  // keys would share Shift, lose double letters, and run past the six-key limit.
  const TAP_MS = 40, TAP_GAP_MS = 5;
  const taps = [];
  let tapping = false;
  let tapTimer = 0;
  function nextTap() {
    const tap = taps.shift();
    tapping = !!tap;
    if (!tap) return;
    const needShift = tap.shift && !shiftHeld();
    if (needShift) press("ShiftLeft");
    if (tap.alt) press("AltRight");
    press(tap.code, tap.el);
    tapTimer = setTimeout(() => {
      release(tap.code, tap.el);
      if (tap.alt) release("AltRight");
      if (needShift) release("ShiftLeft");
      releaseLatchedModifiers();
      tapTimer = setTimeout(nextTap, TAP_GAP_MS);
    }, TAP_MS);
  }
  function queueTap(code, shift, el, alt) {
    taps.push({ code, shift: !!shift, alt: !!alt, el });
    if (!tapping) nextTap();
  }
  function cancelTaps() {
    taps.length = 0;
    clearTimeout(tapTimer);
    tapping = false;
  }
  function tapCode(code) { if (HID.hasOwnProperty(code)) queueTap(code); }
  function sendChar(ch) {
    const mapped = CHAR_HID[ch];
    if (mapped) queueTap(mapped.code, mapped.shift, null, mapped.alt);
  }

  // Strip: [code, label, columns]. "@keyboard" and "@menu" act on this page.
  const F = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12].map((n) => ["F" + n, "F" + n]);
  const ICON = {
    "@keyboard": ["Show or hide the keyboard", '<rect x="2.5" y="5" width="19" height="12" rx="2.5"/><path d="M6.5 9h.01M10 9h.01M14 9h.01M17.5 9h.01M8 13h8M10 21l2-2 2 2"/>'],
    "@paste": ["Paste text", '<rect x="5" y="4.5" width="14" height="16.5" rx="2.5"/><path d="M9 4.5V3h6v3H9V4.5M9 11h6M9 15h4"/>'],
    "@menu": ["Settings", '<path d="M4 7h9M17 7h3M4 17h3M11 17h9"/><circle cx="15" cy="7" r="2"/><circle cx="9" cy="17" r="2"/>']
  };
  // A Mac has no Insert, Print Screen or Menu key, so its strip fills those places differently.
  function stripRows() {
    const mac = os() === "macos";
    const mods = { macos: [["AltLeft", "⌥"], ["MetaLeft", "⌘"]], windows: [["MetaLeft", "Win"], ["AltLeft", "Alt"]], linux: [["MetaLeft", "Super"], ["AltLeft", "Alt"]] }[os()];
    const ctrl = ["ControlLeft", "Ctrl"];
    const spare = mac ? [["Space", "Space", 2]] : [["PrintScreen", "PrtSc"], ["ContextMenu", "Menu"]];
    const arrows = [["ArrowLeft", "←"], ["ArrowDown", "↓"], ["ArrowRight", "→"]];
    const del = ["Delete", mac ? "⌦" : "Del"];
    const twice = (key) => [key[0], key[1], 2];
    if (shape === "tiny") return [
      [13, [["Escape", "Esc"], ["Tab", "Tab"], ["ShiftLeft", "Shift"], ctrl, ...mods, del, ...arrows.slice(0, 1), ["ArrowUp", "↑"], ...arrows.slice(1), ["@paste"], ["@keyboard"]]]
    ];
    if (shape === "wide") return [
      [14, [["Escape", "Esc"], ...F, ["Backspace", "⌫"]]],
      [14, [["Tab", "Tab", 2], ["CapsLock", "Caps"], ["@paste"], ...(mac ? [["ShiftLeft", "Shift", 3]] : [["ShiftLeft", "Shift", 2], ["Insert", "Ins"]]), ["Home", "Home"], ["PageUp", "PgUp"], ["Enter", mac ? "Return" : "Enter", 2], ["@keyboard"], ["ArrowUp", "↑"], ["@menu"]]],
      [14, [twice(ctrl), twice(mods[0]), twice(mods[1]), del, ["End", "End"], ["PageDown", "PgDn"], ...spare, ...arrows]]
    ];
    return [
      [12, F],
      [8, [["Escape", "Esc"], ...(mac ? [["Tab", "Tab", 2], ["CapsLock", "Caps"]] : [["Tab", "Tab"], ["CapsLock", "Caps"], ["Insert", "Ins"]]), ["Home", "Home"], ["PageUp", "PgUp"], ["Backspace", "⌫"], ["Enter", mac ? "↩\ufe0e" : "Enter"]]],
      [8, [["ShiftLeft", "Shift"], ["@paste"], ["@keyboard"], del, ["End", "End"], ["PageDown", "PgDn"], ["ArrowUp", "↑"], ["@menu"]]],
      [8, [ctrl, ...mods, ...spare, ...arrows]]
    ];
  }
  function renderStrip() {
    endHolds();
    strip.innerHTML = stripRows().map(([cols, keys], i) =>
      '<div class="r' + (i || shape === "tiny" ? "" : " fn") + '" style="--cols:' + cols + '">' + keys.map(([code, label, span]) => {
        const style = span ? ' style="grid-column:span ' + span + '"' : "";
        const icon = ICON[code];
        if (icon) return '<button type="button" class="key tool" data-tool="' + code + '" aria-label="' + icon[0] + '"' + style + '><svg class="i" viewBox="0 0 24 24" aria-hidden="true">' + icon[1] + "</svg></button>";
        const on = state.latchedModifiers.has(code) ? " pressed" : "";
        return '<button type="button" class="key' + on + '" data-code="' + code + '" aria-label="' + code + '"' + style + ">" + label + "</button>";
      }).join("") + "</div>").join("");
    indexKeyElements();
    showTyping();
  }

  // Modifiers: tap to latch for the next key, hold to keep down.
  const HOLD_MS = 300;
  const HOLD_KEYS = { ArrowLeft: 1, ArrowRight: 1, ArrowUp: 1, ArrowDown: 1, Backspace: 1, Delete: 1, PageUp: 1, PageDown: 1 };
  const holds = new Map();
  function endHold(id) {
    const info = holds.get(id);
    if (!info) return;
    holds.delete(id);
    const quick = performance.now() - info.t0 < HOLD_MS;
    if (info.mod) {
      if (info.wasLatched) { if (quick) toggleLatchedModifier(info.code, info.el); return; }
      if (quick && state.pressed.has(info.code)) {
        state.pressed.delete(info.code);
        state.latchedModifiers.add(info.code);
      } else release(info.code, info.el);
      return;
    }
    release(info.code, info.el);
    releaseLatchedModifiers();
  }
  function endHolds() { for (const id of [...holds.keys()]) endHold(id); }
  strip.addEventListener("pointerdown", (e) => {
    const el = e.target.closest(".key[data-code]");
    if (!el) return;
    e.preventDefault();
    const code = el.dataset.code;
    if (!MOD[code] && !HOLD_KEYS[code]) { queueTap(code, false, el); return; }
    const wasLatched = state.latchedModifiers.has(code);
    holds.set(e.pointerId, { code, el, t0: performance.now(), mod: !!MOD[code], wasLatched });
    if (!wasLatched) press(code, el);
  });
  window.addEventListener("pointerup", (e) => endHold(e.pointerId));
  window.addEventListener("pointercancel", (e) => endHold(e.pointerId));
  window.addEventListener("blur", () => { endHolds(); cancelTaps(); });

  // Cancelling touchstart keeps the system keyboard open and stops the page from scrolling.
  let wasTyping = false;
  function holdFocus(e) {
    if (!active) return;
    wasTyping = document.activeElement === input;
    if (e.cancelable && !e.target.closest("[data-tool]")) e.preventDefault();
  }
  strip.addEventListener("touchstart", holdFocus, { passive: false });
  pad.addEventListener("touchstart", holdFocus, { passive: false });
  strip.addEventListener("pointerdown", (e) => { if (e.pointerType === "mouse") wasTyping = document.activeElement === input; }, true);
  strip.addEventListener("click", (e) => {
    const tool = e.target.closest("[data-tool]");
    if (!tool) return;
    if (tool.dataset.tool === "@menu") { input.blur(); openPanel(); return; }
    if (tool.dataset.tool === "@paste") { openPanel("paste"); return; }
    if (wasTyping) input.blur(); else input.focus({ preventScroll: true });
  });

  // System keyboard
  function resetInput() {
    input.value = SEED;
    try { input.setSelectionRange(1, 1); } catch {}
  }
  const recentlySpecial = () => performance.now() - lastSpecialAt < 80;
  input.addEventListener("keydown", (e) => {
    const code = SPECIAL_KEYS[e.code] ? e.code : SPECIAL_KEYS[e.key] ? e.key : "";
    if (!code) return;
    e.preventDefault();
    lastSpecialAt = performance.now();
    tapCode(code);
  });
  // A paste goes to the fast path instead of key by key.
  input.addEventListener("paste", (e) => {
    const text = e.clipboardData ? e.clipboardData.getData("text/plain") : "";
    e.preventDefault();
    if (text) pasteText(text);
  });
  let handled = false;
  input.addEventListener("beforeinput", (e) => {
    handled = false;
    const type = e.inputType || "";
    // Only the echo of a special key is a duplicate. Text typed right after it is not.
    const text = type === "insertText" && e.data && e.data !== "\n" && e.data !== "\t";
    if (recentlySpecial() && !text) { e.preventDefault(); return; }
    if (text) for (const ch of e.data) sendChar(ch);
    else if (type === "insertLineBreak" || type === "insertParagraph" || (type === "insertText" && e.data === "\n")) tapCode("Enter");
    else if (type.indexOf("delete") === 0) tapCode("Backspace");
    else return;
    e.preventDefault();
    handled = true;
  });
  input.addEventListener("input", () => {
    if (!handled && !recentlySpecial() && input.value !== SEED) {
      if (!input.value) tapCode("Backspace");
      else for (const ch of input.value.replace(/\u200b/g, "")) sendChar(ch);
    }
    handled = false;
    resetInput();
  });
  input.addEventListener("focus", () => { resetInput(); showTyping(); layout(); });
  input.addEventListener("blur", () => { showTyping(); layout(); });
  function showTyping() {
    const key = strip.querySelector('[data-tool="@keyboard"]');
    if (key) key.setAttribute("aria-pressed", String(document.activeElement === input));
  }

  // Fit everything into the part of the screen the system keyboard leaves free.
  function layout() {
    const vv = window.visualViewport;
    const height = vv ? vv.height : window.innerHeight;
    const keyboard = window.innerHeight - height > 120;
    body.classList.toggle("typing", keyboard);
    root.style.setProperty("--top", (vv ? Math.max(0, vv.offsetTop) : 0) + "px");
    root.style.setProperty("--h", height + "px");
    const phone = Math.min(screen.width, screen.height) < 500;
    const next = height < 150 ? "tiny" : phone && window.innerWidth > window.innerHeight ? "side" : window.innerWidth >= 700 ? "wide" : "tall";
    if (next !== shape) {
      shape = next;
      body.classList.toggle("tiny", next === "tiny");
      body.classList.toggle("side", next === "side");
      body.classList.toggle("wide", next === "wide");
      if (active) renderStrip();
    }
  }
  if (window.visualViewport) {
    visualViewport.addEventListener("resize", layout);
    visualViewport.addEventListener("scroll", layout);
  }
  window.addEventListener("resize", layout);
  function setActive(on) {
    active = on;
    layout();
    if (on) renderStrip();
    else { input.blur(); strip.innerHTML = ""; }
    indexKeyElements();
  }
  return { setActive, renderStrip: () => { if (active) renderStrip(); }, };
};
