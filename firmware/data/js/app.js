(() => {
  "use strict";
  // HID keyboard usage IDs (USB HID Usage Tables, Keyboard/Keypad page 0x07).
  const HID = {
    Escape:0x29, Backspace:0x2a, Tab:0x2b, Enter:0x28, Space:0x2c,
    CapsLock:0x39, F1:0x3a,F2:0x3b,F3:0x3c,F4:0x3d,F5:0x3e,F6:0x3f,F7:0x40,F8:0x41,F9:0x42,F10:0x43,F11:0x44,F12:0x45,F13:0x68,F14:0x69,F15:0x6a,
    PrintScreen:0x46,ScrollLock:0x47,Pause:0x48,Insert:0x49,Home:0x4a,PageUp:0x4b,Delete:0x4c,End:0x4d,PageDown:0x4e,
    ArrowRight:0x4f,ArrowLeft:0x50,ArrowDown:0x51,ArrowUp:0x52,NumLock:0x53,
    ContextMenu:0x65,
    NumLock:0x53,NumpadDivide:0x54,NumpadMultiply:0x55,NumpadSubtract:0x56,
    NumpadAdd:0x57,NumpadEnter:0x58,Numpad1:0x59,Numpad2:0x5a,
    Numpad3:0x5b,Numpad4:0x5c,Numpad5:0x5d,Numpad6:0x5e,
    Numpad7:0x5f,Numpad8:0x60,Numpad9:0x61,Numpad0:0x62,
    NumpadDecimal:0x63,IntlBackslash:0x64,NumpadEqual:0x67,
    PrintScreen:0x46,ScrollLock:0x47,Pause:0x48,
    Minus:0x2d,Equal:0x2e,BracketLeft:0x2f,BracketRight:0x30,Backslash:0x31,Semicolon:0x33,Quote:0x34,Backquote:0x35,Comma:0x36,Period:0x37,Slash:0x38
  };
  "ABCDEFGHIJKLMNOPQRSTUVWXYZ".split("").forEach((c,i)=>HID["Key"+c]=0x04+i);
  "123456789".split("").forEach((c,i)=>HID["Digit"+c]=0x1e+i); HID.Digit0=0x27;
  ["ControlLeft","ShiftLeft","AltLeft","MetaLeft","ControlRight","ShiftRight","AltRight","MetaRight"].forEach(k=>HID[k]=0);
  const MOD = {ControlLeft:0x01,ShiftLeft:0x02,AltLeft:0x04,MetaLeft:0x08,ControlRight:0x10,ShiftRight:0x20,AltRight:0x40,MetaRight:0x80};
  function isLatchKey(code){return !!MOD[code];}
  const state = {keyboardCapture:false,mouseCapture:false,pressed:new Set(),latchedModifiers:new Set(),modifiers:0,mouseButtons:0,trackPointer:null,lastTrack:null};
  const $ = id => document.getElementById(id);

  // Keep HID input on one persistent connection; coalesce trackpad motion to one report per frame.
  function sendHid(payload){Orhid.sendHid(payload);}
  let mousePending={buttons:0,dx:0,dy:0,wheel:0,pan:0},mouseFrame=0,mouseTimer=0,lastMouseButtons=0,lastMouseLog=0,dropTimer=0,lastPadTapAt=0;
  function clamp127(n){return n>127?127:n<-127?-127:n;}
  function flushMouse(){
    if(mouseFrame){cancelAnimationFrame(mouseFrame);mouseFrame=0;}
    if(mouseTimer){clearTimeout(mouseTimer);mouseTimer=0;}
    const dx=Math.round(mousePending.dx),dy=Math.round(mousePending.dy);
    const wheel=clamp127(Math.round(mousePending.wheel)),pan=clamp127(Math.round(mousePending.pan));
    mousePending.dx-=dx;mousePending.dy-=dy;mousePending.wheel-=wheel;mousePending.pan-=pan;
    if(!dx&&!dy&&!wheel&&!pan)return;
    sendHid({type:"mouse",buttons:lastMouseButtons,dx,dy,wheel,pan});
  }
  function scheduleMouse(){
    const heavy=Math.abs(mousePending.dx)+Math.abs(mousePending.dy)+Math.abs(mousePending.wheel)+Math.abs(mousePending.pan)>28;
    if(heavy){flushMouse();return;}
    if(!mouseFrame)mouseFrame=requestAnimationFrame(flushMouse);
    if(!mouseTimer)mouseTimer=setTimeout(flushMouse,8);
  }
  const transport = {
    key(action, modifier, keycode) {
      if (window.Orhid && Orhid.sendKey) Orhid.sendKey(action==="press", modifier, keycode);
      else sendHid({type:"key",action,modifier,keycode});
    },
    mouse(buttons, dx, dy, wheel=0, pan=0) {
      if(buttons!==lastMouseButtons){flushMouse();lastMouseButtons=buttons;sendHid({type:"mouse",buttons,dx:0,dy:0,wheel:0,pan:0});}
      if(dx||dy||wheel||pan){mousePending.buttons=buttons;mousePending.dx+=dx;mousePending.dy+=dy;mousePending.wheel+=wheel;mousePending.pan+=pan;scheduleMouse();}
    },
    releaseAll() { if(dropTimer){clearTimeout(dropTimer);dropTimer=0;}flushMouse();state.pressed.clear();state.latchedModifiers.clear();state.modifiers=0;state.mouseButtons=0;lastMouseButtons=0;mousePending={buttons:0,dx:0,dy:0,wheel:0,pan:0};if(typeof pointerHolds!=="undefined")pointerHolds.clear();sendHid({type:"release"});document.querySelectorAll(".key.pressed,.key.physical-pressed").forEach(k=>k.classList.remove("pressed","physical-pressed")); }
  };
  const ACTION_LOG_KEY="orhid-actions-v1";
  let actionLog=[];
  try{const stored=JSON.parse(localStorage.getItem(ACTION_LOG_KEY)||"[]");if(Array.isArray(stored))actionLog=stored.slice(0,200);}catch{}
  function appendLogEntry(entry,prepend=true){const list=$("eventLog"),row=document.createElement("div"),time=document.createElement("time"),body=document.createElement("span");time.textContent=entry.time;body.innerHTML="<strong>"+escapeHtml(entry.type)+"</strong> "+escapeHtml(JSON.stringify(entry.data||{}));row.className="event";row.append(time,body);prepend?list.prepend(row):list.append(row);while(list.children.length>200)list.lastChild.remove();}
  function log(type,data) {if(type==="MOUSE_ACTIVITY")return;const entry={time:new Date().toLocaleTimeString(),type,data:data||{}};actionLog.unshift(entry);actionLog=actionLog.slice(0,200);appendLogEntry(entry);}
  function restoreActionLog(){const list=$("eventLog");if(!list)return;list.innerHTML="";actionLog.slice(0,200).reverse().forEach(entry=>appendLogEntry(entry));if(!actionLog.length)list.innerHTML='<div class="event"><time>--:--:--</time><span>Ready. Actions will appear here.</span></div>';}
  function escapeHtml(s){return String(s).replace(/[&<>"']/g,c=>({"&":"&amp;","<":"&lt;",">":"&gt;",'"':"&quot;","'":"&#39;"}[c]));}
  restoreActionLog();
  function modifierMask(){
    let m=0;
    state.pressed.forEach(code=>{m|=MOD[code]||0;});
    state.latchedModifiers.forEach(code=>{m|=MOD[code]||0;});
    return m;
  }
  function press(code, el) {
    if (!HID.hasOwnProperty(code) || state.pressed.has(code)) return;
    state.pressed.add(code);
    const mods=modifierMask();
    transport.key("press",mods,HID[code]);
    state.modifiers=mods;if(el)el.classList.add("pressed");
  }
  function release(code, el) {
    if (!state.pressed.has(code)) return;
    state.pressed.delete(code);
    const bit=MOD[code]||0;
    if(el)el.classList.remove("pressed");
    transport.key("release",bit,HID[code]);
    state.modifiers=modifierMask();
  }
  const keyEls=new Map();
  function indexKeyElements(){keyEls.clear();document.querySelectorAll(".key[data-code]").forEach(el=>{const code=el.dataset.code;let list=keyEls.get(code);if(!list){list=[];keyEls.set(code,list);}list.push(el);});}
  function setPhysicalKeyHighlight(code,down){const list=keyEls.get(code);if(!list)return;for(const el of list)el.classList.toggle("physical-pressed",down);}
  function toggleLatchedModifier(code,el){
    const bit=MOD[code]||0;
    const hid=HID[code]||0;
    if(!bit&&!hid)return;
    const ons=document.querySelectorAll('.key[data-code="'+code+'"]');
    if(state.latchedModifiers.has(code)){
      state.latchedModifiers.delete(code);ons.forEach(k=>k.classList.remove("pressed"));
      transport.key("release",bit,hid);
    }else{
      state.latchedModifiers.add(code);ons.forEach(k=>k.classList.add("pressed"));
      transport.key("press",bit,hid);
    }
  }
  function releaseLatchedModifiers(){
    state.latchedModifiers.forEach(code=>{
      const bit=MOD[code]||0;
      transport.key("release",bit,HID[code]||0);
      document.querySelectorAll('.key[data-code="'+code+'"]').forEach(k=>k.classList.remove("pressed"));
    });
    state.latchedModifiers.clear();
  }

  const pref=(key,fallback)=>{try{return localStorage.getItem("orhid-"+key)||fallback;}catch{return fallback;}};
  const savePref=(key,value)=>{try{localStorage.setItem("orhid-"+key,value);}catch{}};

  // Drawn keyboard: [code, label, width, shifted label]
  const L=(s)=>s.split("").map(c=>["Key"+c,c]);
  const ROWS=[
    [["Escape","Esc",1.5],...[1,2,3,4,5,6,7,8,9,10,11,12].map(n=>["F"+n,"F"+n])],
    [["Backquote","`",1,"~"],...["!","@","#","$","%","^","&","*","(",")"].map((s,i)=>["Digit"+(i+1)%10,String((i+1)%10),1,s]),["Minus","-",1,"_"],["Equal","=",1,"+"],["Backspace","Backspace",2]],
    [["Tab","Tab",1.5],...L("QWERTYUIOP"),["BracketLeft","[",1,"{"],["BracketRight","]",1,"}"],["Backslash","\\",1.5,"|"]],
    [["CapsLock","Caps Lock",1.75],...L("ASDFGHJKL"),["Semicolon",";",1,":"],["Quote","'",1,'"'],["Enter","Enter",2.25]],
    [["ShiftLeft","Shift",2.25],...L("ZXCVBNM"),["Comma",",",1,"<"],["Period",".",1,">"],["Slash","/",1,"?"],["ShiftRight","Shift",2.75]]
  ];
  const BOTTOM={
    macos:[["ControlLeft","Control",1.5],["AltLeft","Option",1.5],["MetaLeft","Command",1.75],["Space","",5.5],["MetaRight","Command",1.75],["AltRight","Option",1.5],["ControlRight","Control",1.5]],
    windows:[["ControlLeft","Ctrl",1.5],["MetaLeft","Win",1.25],["AltLeft","Alt",1.25],["Space","",6],["AltRight","Alt",1.25],["MetaRight","Win",1.25],["ContextMenu","Menu",1.25],["ControlRight","Ctrl",1.25]],
    linux:[["ControlLeft","Ctrl",1.5],["MetaLeft","Super",1.25],["AltLeft","Alt",1.25],["Space","",6],["AltRight","AltGr",1.25],["MetaRight","Super",1.25],["ContextMenu","Menu",1.25],["ControlRight","Ctrl",1.25]]
  };
  // Only keys that a keyboard made for that computer has. A Mac takes Print Screen, Scroll Lock and
  // Pause as F13 to F15, has no Insert, and its number pad has Clear and = instead of Num Lock.
  const PC_NAV=[["PrintScreen","PrtSc"],["ScrollLock","ScrLk"],["Pause","Pause"],["Insert","Ins"],["Home","Home"],["PageUp","PgUp"],["Delete","Del"],["End","End"],["PageDown","PgDn"],0,0,0,0,["ArrowUp","↑"],0,["ArrowLeft","←"],["ArrowDown","↓"],["ArrowRight","→"]];
  const MAC_NAV=[["F13","F13"],["F14","F14"],["F15","F15"],["Delete","⌦",0,0,"tall"],["Home","Home"],["PageUp","PgUp"],["End","End"],["PageDown","PgDn"],0,0,0,0,["ArrowUp","↑"],0,["ArrowLeft","←"],["ArrowDown","↓"],["ArrowRight","→"]];
  const PC_NUM=[["NumLock","Num"],["NumpadDivide","/"],["NumpadMultiply","*"],["NumpadSubtract","−"],["Numpad7","7"],["Numpad8","8"],["Numpad9","9"],["NumpadAdd","+",0,0,"tall"],["Numpad4","4"],["Numpad5","5"],["Numpad6","6"],["Numpad1","1"],["Numpad2","2"],["Numpad3","3"],["NumpadEnter","Enter",0,0,"tall"],["Numpad0","0",0,0,"wide"],["NumpadDecimal","."]];
  const MAC_NUM=[["NumLock","Clear"],["NumpadEqual","="],["NumpadDivide","/"],["NumpadMultiply","*"],["Numpad7","7"],["Numpad8","8"],["Numpad9","9"],["NumpadSubtract","−"],["Numpad4","4"],["Numpad5","5"],["Numpad6","6"],["NumpadAdd","+"],["Numpad1","1"],["Numpad2","2"],["Numpad3","3"],["NumpadEnter","Enter",0,0,"tall"],["Numpad0","0",0,0,"wide"],["NumpadDecimal","."]];
  const MAC_LABELS={Backspace:"Delete",Enter:"Return"};
  function keyHtml(k){
    if(!k)return "<span></span>";
    const [code,label,width,shifted,extra]=k,plain=/^(Key|Digit|Numpad\d|Space)/.test(code)||shifted;
    const inner=shifted?"<small>"+escapeHtml(shifted)+"</small>"+escapeHtml(label):escapeHtml(label);
    return '<button type="button" class="key'+(plain?"":" alt")+(extra?" "+extra:"")+'" data-code="'+code+'" aria-label="'+escapeHtml(label==="⌦"?"Forward delete":label||code)+'"'+(width?' style="flex:'+width+'"':"")+">"+inner+"</button>";
  }
  const row=keys=>'<div class="row">'+keys.map(k=>keyHtml(k[2]?k:[k[0],k[1],1,k[3]])).join("")+"</div>";
  function drawKeys(){
    const mac=os==="macos";
    const rows=mac?ROWS.map(r=>r.map(k=>MAC_LABELS[k[0]]?[k[0],MAC_LABELS[k[0]],...k.slice(2)]:k)):ROWS;
    $("mainKeys").innerHTML=[...rows,BOTTOM[os]].map(row).join("");
    $("navKeys").innerHTML=(mac?MAC_NAV:PC_NAV).map(keyHtml).join("");
    $("keypad").innerHTML=(mac?MAC_NUM:PC_NUM).map(keyHtml).join("");
    bindKeyElements(document.querySelectorAll("#desk .key[data-code]"));
  }

  const HOLD_MS=300;
  const pointerHolds=new Map();
  function endPointerHold(pointerId){
    const info=pointerHolds.get(pointerId);
    if(!info)return;
    pointerHolds.delete(pointerId);
    const dt=performance.now()-info.t0;
    if(info.kind==="mod"){
      if(info.wasLatched){
        if(dt<HOLD_MS)toggleLatchedModifier(info.code,info.el);
        return;
      }
      if(dt<HOLD_MS){
        state.pressed.delete(info.code);
        state.latchedModifiers.add(info.code);
        document.querySelectorAll('.key[data-code="'+info.code+'"]').forEach(k=>k.classList.add("pressed"));
      }else{
        release(info.code,info.el);
      }
      return;
    }
    release(info.code,info.el);
    releaseLatchedModifiers();
  }
  function bindKeyElements(elements) {
    elements.forEach(el=>{
      if(el.dataset.bound==="true")return;
      el.dataset.bound="true";
      const code=el.dataset.code;
      if(!code)return;
      el.addEventListener("pointerdown",e=>{
        e.preventDefault();e.stopPropagation();
        el.setPointerCapture?.(e.pointerId);
        if(isLatchKey(code)){
          const wasLatched=state.latchedModifiers.has(code);
          pointerHolds.set(e.pointerId,{kind:"mod",code,el,t0:performance.now(),wasLatched});
          if(!wasLatched)press(code,el);
        }else{
          pointerHolds.set(e.pointerId,{kind:"key",code,el,t0:performance.now()});
          press(code,el);
        }
      },{passive:false});
      ["pointerup","pointercancel","lostpointercapture"].forEach(ev=>el.addEventListener(ev,e=>endPointerHold(e.pointerId)));
      el.addEventListener("contextmenu",e=>e.preventDefault());
    });
  }

  let os=pref("os","macos");
  if(!BOTTOM[os])os="macos";
  let native=null;
  function setOs(next,record){
    if(record){transport.releaseAll();savePref("os",next);log("KEYBOARD_LAYOUT",{os:next});}
    os=next;
    document.documentElement.dataset.os=os;
    drawKeys();
    document.querySelectorAll("[data-os-choice]").forEach(b=>b.setAttribute("aria-pressed",String(b.dataset.osChoice===os)));
    if(native)native.renderStrip();
    indexKeyElements();
  }
  document.addEventListener("click",e=>{const b=e.target.closest("[data-os-choice]");if(b)setOs(b.dataset.osChoice,true);});
  function setKeypad(on){$("keypad").hidden=!on;$("toggleKeypad").setAttribute("aria-pressed",String(on));}
  $("toggleKeypad").addEventListener("click",()=>{const on=$("keypad").hidden;setKeypad(on);savePref("keypad",on?"1":"0");});
  setKeypad(pref("keypad","0")==="1");

  function setSwitch(button,on){button.setAttribute("aria-checked",String(on));button.classList.toggle("active",on);}
  function setKeyboardCapture(on){
    state.keyboardCapture=on;setSwitch($("keyboardSwitch"),on);
    log("KEYBOARD_CAPTURE",{enabled:on});
    if(!on)transport.releaseAll();
  }
  function mouseLockTarget(){
    const target=document.body;
    if(target && !target.hasAttribute("tabindex")) target.setAttribute("tabindex","-1");
    return target;
  }
  function mousePointerLocked(){
    const locked=document.pointerLockElement;
    return locked===document.body || locked===document.documentElement;
  }
  function setMouseCapture(on){
    if(!on){if(document.pointerLockElement)document.exitPointerLock();state.mouseCapture=false;setSwitch($("mouseSwitch"),false);return;}
    // Lock the page rather than the toggle button. Pointer-lock retargets later clicks
    // to the locked element, and a locked toggle treats that click as uncapture.
    const target=mouseLockTarget();
    if(target && target.requestPointerLock){
      try{target.focus({preventScroll:true});}catch{}
      const req=target.requestPointerLock();
      if(req&&typeof req.catch==="function") req.catch(()=>{log("ERROR",{message:"Could not capture mouse. Try clicking the capture button again."});setMouseCapture(false);});
    }
    else {log("ERROR",{message:"Pointer Lock is not supported by this browser"});setMouseCapture(false);}
  }
  $("keyboardSwitch").addEventListener("click",()=>setKeyboardCapture(!state.keyboardCapture));
  $("mouseSwitch").addEventListener("click",()=>setMouseCapture(!state.mouseCapture));
  document.addEventListener("pointerlockchange",()=>{
    state.mouseCapture=mousePointerLocked();
    setSwitch($("mouseSwitch"),state.mouseCapture);
    log("MOUSE_CAPTURE",{enabled:state.mouseCapture});
    if(!state.mouseCapture)transport.releaseAll();
  });
  document.addEventListener("pointerlockerror",()=>{log("ERROR",{message:"Could not capture mouse. Try clicking the capture button again."});setMouseCapture(false);});
  const keyCapture=Orhid.createKeyCapture({MOD,state,press,release,highlight:setPhysicalKeyHighlight});
  document.addEventListener("keydown",e=>{
    const code=e.code;
    if((e.key==="Escape"||code==="Escape") && (state.mouseCapture || mousePointerLocked())){
      setMouseCapture(false);
    }
    if(HID.hasOwnProperty(code))keyCapture.down(e,state.keyboardCapture && !e.target.closest("input,textarea,select,[contenteditable=true]"));
  },{capture:true,passive:false});
  document.addEventListener("keyup",e=>{
    if(HID.hasOwnProperty(e.code))keyCapture.up(e,state.keyboardCapture);
  },{capture:true,passive:false});
  window.addEventListener("blur",()=>transport.releaseAll());
  document.addEventListener("visibilitychange",()=>{if(document.hidden)transport.releaseAll();});

  // Physical mouse: Pointer Lock provides relative movement; Escape exits capture.
  document.addEventListener("mousemove",e=>{
    if(state.mouseCapture && document.pointerLockElement){transport.mouse(state.mouseButtons,e.movementX,e.movementY,0);}
  });
  document.addEventListener("mousedown",e=>{
    if(!state.mouseCapture)return;
    e.preventDefault();
    const b=e.button===0?1:e.button===2?2:e.button===1?4:0;
    state.mouseButtons|=b;transport.mouse(state.mouseButtons,0,0,0);
  });
  document.addEventListener("mouseup",e=>{
    if(!state.mouseCapture)return;
    e.preventDefault();
    const b=e.button===0?1:e.button===2?2:e.button===1?4:0;
    state.mouseButtons&=~b;transport.mouse(state.mouseButtons,0,0,0);
  });
  document.addEventListener("wheel",e=>{if(state.mouseCapture){e.preventDefault();transport.mouse(state.mouseButtons,0,0,Math.sign(e.deltaY));}},{passive:false});
  document.addEventListener("contextmenu",e=>{if(state.mouseCapture)e.preventDefault();});

  const pad=$("trackpad");let trackGesture=null;
  const PAD_GAIN=1.75, PAD_SCROLL=20, PAD_START=2.5, PAD_TWO_TAP=16, PAD_RESUME=12, PAD_PRESS=80, PAD_DROP=380, PAD_TAPDRAG=480, PAD_TAP_MS=360, PAD_TWO_TAP_MS=520;
  function padCentroid(map){let x=0,y=0,n=0;map.forEach(p=>{x+=p.x;y+=p.y;n++;});return n?{x:x/n,y:y/n}:{x:0,y:0};}
  function setMouseButtons(buttons){
    if(state.mouseButtons===buttons)return;
    state.mouseButtons=buttons;
    transport.mouse(buttons,0,0,0);
  }
  function clickMouse(button){setMouseButtons(state.mouseButtons|button);setMouseButtons(state.mouseButtons&~button);}
  function cancelDrop(){if(dropTimer){clearTimeout(dropTimer);dropTimer=0;}}
  function armDrop(){cancelDrop();dropTimer=setTimeout(()=>{dropTimer=0;setMouseButtons(state.mouseButtons&~1);},PAD_DROP);}
  function beginDrag(){
    if(!trackGesture||trackGesture.dragging||trackGesture.twoFinger)return;
    trackGesture.dragging=true;
    cancelDrop();
    setMouseButtons(state.mouseButtons|1);
  }
  function newGesture(x,y,tapDrag){
    return {started:performance.now(),pointers:new Map(),moved:false,twoFinger:false,scrolled:false,cancelled:false,dragging:false,tapDrag,last:{x,y},scrollAt:null,twoOrigin:null,fx:0,fy:0,wheelFrac:0,panFrac:0};
  }
  function applyPadMove(e){
    if(!trackGesture||!trackGesture.pointers.has(e.pointerId))return;
    const prev=trackGesture.pointers.get(e.pointerId);
    const stepped=Math.hypot(e.clientX-prev.x,e.clientY-prev.y)>PAD_START;
    trackGesture.pointers.set(e.pointerId,{x:e.clientX,y:e.clientY});
    if(trackGesture.pointers.size>=2){
      trackGesture.twoFinger=true;
      if(!trackGesture.twoOrigin)trackGesture.twoOrigin=padCentroid(trackGesture.pointers);
    }
    if(trackGesture.twoFinger){
      if(trackGesture.pointers.size<2){
        // One finger stayed down after scrolling. Once it clearly moves, it steers the mouse again.
        if(!trackGesture.scrolled||Math.hypot(e.clientX-trackGesture.last.x,e.clientY-trackGesture.last.y)<PAD_RESUME)return;
        trackGesture.twoFinger=false;trackGesture.moved=true;
        trackGesture.last={x:e.clientX,y:e.clientY};
        return;
      }
      const c=padCentroid(trackGesture.pointers);
      if(!trackGesture.twoOrigin)trackGesture.twoOrigin=c;
      const total=Math.hypot(c.x-trackGesture.twoOrigin.x,c.y-trackGesture.twoOrigin.y);
      if(total>PAD_TWO_TAP)trackGesture.scrolled=true;
      if(!trackGesture.scrolled)return;
      const last=trackGesture.scrollAt||c;
      trackGesture.scrollAt=c;
      trackGesture.wheelFrac+= (c.y-last.y)/PAD_SCROLL;
      trackGesture.panFrac+= (c.x-last.x)/PAD_SCROLL;
      let wheel=0,pan=0;
      if(Math.abs(trackGesture.wheelFrac)>=1){wheel=Math.trunc(trackGesture.wheelFrac);trackGesture.wheelFrac-=wheel;}
      if(Math.abs(trackGesture.panFrac)>=1){pan=Math.trunc(trackGesture.panFrac);trackGesture.panFrac-=pan;}
      if(wheel||pan)transport.mouse(state.mouseButtons,0,0,-wheel,pan);
      return;
    }
    if(stepped&&!trackGesture.moved){
      trackGesture.moved=true;
      const held=performance.now()-trackGesture.started;
      if(trackGesture.tapDrag||held>=PAD_PRESS)beginDrag();
    }
    if(!trackGesture.moved)return;
    let dx=(e.clientX-trackGesture.last.x)*PAD_GAIN, dy=(e.clientY-trackGesture.last.y)*PAD_GAIN;
    if(Math.hypot(dx,dy)>12){dx*=1.3;dy*=1.3;}
    trackGesture.last={x:e.clientX,y:e.clientY};
    trackGesture.fx+=dx;trackGesture.fy+=dy;
    const ix=Math.round(trackGesture.fx),iy=Math.round(trackGesture.fy);
    trackGesture.fx-=ix;trackGesture.fy-=iy;
    if(ix||iy)transport.mouse(state.mouseButtons,ix,iy,0);
  }
  pad.addEventListener("pointerdown",e=>{
    if(e.pointerType==="mouse" && e.button!==0)return;
    e.preventDefault();try{pad.setPointerCapture(e.pointerId);}catch{}
    const tapDrag=performance.now()-lastPadTapAt<PAD_TAPDRAG;
    cancelDrop();
    if(!trackGesture)trackGesture=newGesture(e.clientX,e.clientY,tapDrag);
    else if(trackGesture.pointers.size>0){trackGesture.twoFinger=true;trackGesture.scrollAt=null;trackGesture.twoOrigin=null;}
    if(tapDrag)trackGesture.tapDrag=true;
    trackGesture.pointers.set(e.pointerId,{x:e.clientX,y:e.clientY});
    if(trackGesture.pointers.size>=2){
      trackGesture.twoFinger=true;
      trackGesture.twoOrigin=padCentroid(trackGesture.pointers);
      trackGesture.scrollAt=trackGesture.twoOrigin;
    }
    pad.classList.add("active");
  },{passive:false});
  pad.addEventListener("pointermove",e=>{
    const batch=e.getCoalescedEvents?e.getCoalescedEvents():[];
    for(const ev of batch.length?batch:[e])applyPadMove(ev);
  });
  function endTrack(e,cancelled=false){
    if(!trackGesture||!trackGesture.pointers.has(e.pointerId))return;
    if(cancelled&&!trackGesture.twoFinger)trackGesture.cancelled=true;
    trackGesture.pointers.delete(e.pointerId);
    if(trackGesture.pointers.size===1){
      const remain=[...trackGesture.pointers.values()][0];
      trackGesture.last={x:remain.x,y:remain.y};trackGesture.scrollAt=null;
    }
    if(!trackGesture.pointers.size){
      const gesture=trackGesture;trackGesture=null;pad.classList.remove("active");flushMouse();
      if(gesture.dragging)armDrop();
      else if(!gesture.cancelled){
        const held=performance.now()-gesture.started;
        if(gesture.twoFinger){
          if(!gesture.scrolled&&held<PAD_TWO_TAP_MS)clickMouse(2);
        }else if(!gesture.moved&&held<PAD_TAP_MS){
          clickMouse(1);
          lastPadTapAt=performance.now();
        }
      }
    }
  }
  pad.addEventListener("pointerup",e=>endTrack(e));
  pad.addEventListener("pointercancel",e=>endTrack(e,true));
  // The browser may never report that a finger was lifted. The finger left behind would turn every
  // later touch into scrolling, so compare with the fingers that really are on the pad.
  pad.addEventListener("touchstart",e=>{
    if(!trackGesture||e.targetTouches.length!==1||trackGesture.pointers.size<2)return;
    const [id,at]=[...trackGesture.pointers].pop();
    if(trackGesture.dragging)armDrop();
    trackGesture=newGesture(at.x,at.y,false);
    trackGesture.pointers.set(id,at);
  },{passive:true});
  function dropLifted(e){
    const touches=[...e.targetTouches];
    while(trackGesture&&trackGesture.pointers.size>touches.length){
      let lifted=null,far=-1;
      trackGesture.pointers.forEach((p,id)=>{
        const near=Math.min(...touches.map(t=>Math.hypot(t.clientX-p.x,t.clientY-p.y)));
        if(near>far){far=near;lifted=id;}
      });
      endTrack({pointerId:lifted},e.type!=="touchend");
    }
  }
  pad.addEventListener("touchend",dropLifted,{passive:true});
  pad.addEventListener("touchcancel",dropLifted,{passive:true});
  pad.addEventListener("pointerdown",()=>{$("padHint").classList.add("gone");});
  document.querySelectorAll("[data-release-all]").forEach(b=>b.addEventListener("click",()=>{Orhid.stopText();transport.releaseAll();}));
  $("clearLog").addEventListener("click",()=>{actionLog=[];$("eventLog").innerHTML="";});

  // Link state
  const LINK={on:"Connected",wait:"Connecting…",off:"Not connected",signin:"Sign in",replaced:"In use elsewhere"};
  let usbReady=true,link="wait";
  function showLink(){
    const ready=link==="on"&&!usbReady;
    document.documentElement.dataset.link=ready?"wait":link==="on"?"on":link==="wait"?"wait":"off";
    $("linkText").textContent=$("linkNoteText").textContent=ready?"Computer not detected on USB":LINK[link];
  }
  Orhid.onLink(next=>{link=next;showLink();});

  // Touch or desktop screen
  function applyScreen(){
    const choice=pref("screen","auto");
    const touch=choice==="touch"||(choice==="auto"&&matchMedia("(pointer: coarse)").matches);
    document.body.classList.toggle("touch",touch);
    native.setActive(touch);
  }
  native=Orhid.attachNativeKeyboard({HID,MOD,state,press,release,toggleLatchedModifier,releaseLatchedModifiers,indexKeyElements,$,os:()=>os,openPanel:name=>openPanel(name),pasteText:text=>{openPanel("paste");pasteText(text);}});
  setOs(os,false);
  applyScreen();
  $("screenSelect").value=pref("screen","auto");
  $("screenSelect").addEventListener("change",e=>{savePref("screen",e.target.value);applyScreen();});

  // Panel
  const panel=$("panel"),tabs=[...document.querySelectorAll("#tabs button")];
  let opener=null;
  function showTab(name){
    if(name==="settings")followUpdate();
    tabs.forEach(b=>b.setAttribute("aria-pressed",String(b.dataset.tab===(name==="about"?"settings":name))));
    document.querySelectorAll("#panel section").forEach(s=>{s.hidden=s.id!=="tab-"+name;});
    if(name!=="paste"&&name!=="about")savePref("tab",name);
  }
  function openPanel(name){
    opener=document.activeElement;
    showTab(name||pref("tab","network"));
    panel.hidden=$("scrim").hidden=false;
    $(name==="paste"?"pasteBox":"closePanel").focus({preventScroll:true});
    refreshStatus();
  }
  function closePanel(){
    if(panel.hidden)return;
    panel.hidden=$("scrim").hidden=true;
    if(opener&&opener!==document.body&&opener.id!=="nativeInput")opener.focus({preventScroll:true});
    else if(document.activeElement)document.activeElement.blur();
  }
  tabs.forEach(b=>b.addEventListener("click",()=>showTab(b.dataset.tab)));
  document.querySelectorAll("[data-open]").forEach(b=>b.addEventListener("click",()=>openPanel(b.dataset.open)));
  $("closePanel").addEventListener("click",closePanel);
  $("scrim").addEventListener("click",closePanel);
  // About is a page of Settings. Going back returns to the same place in the list.
  let settingsScroll=0;
  const panelBody=panel.querySelector(".body");
  $("openAbout").addEventListener("click",()=>{settingsScroll=panelBody.scrollTop;showTab("about");panelBody.scrollTop=0;$("closeAbout").focus({preventScroll:true});});
  $("closeAbout").addEventListener("click",()=>{showTab("settings");panelBody.scrollTop=settingsScroll;$("openAbout").focus({preventScroll:true});});
  $("aboutYear").textContent=Math.max(2026,new Date().getFullYear());
  document.addEventListener("keydown",e=>{if(e.key==="Escape")closePanel();});

  // Paste a text here, and the device types it on the computer.
  // Typographic characters have no key. These are what a keyboard would have given.
  const PLAIN={"\u2018":"'","\u2019":"'","\u201a":"'","\u201c":'"',"\u201d":'"',"\u201e":'"',"\u2013":"-","\u2014":"-","\u2212":"-","\u2026":"...","\u00a0":" ","\u202f":" ","\u2028":"\n","\u2029":"\n"};
  let typing=false;
  function keysFor(text){
    const keys=[],missing=new Set();let changed=false;
    for(const ch of text.replace(/\r\n?/g,"\n").normalize("NFC").replace(/[\u200b\ufeff]/g,"")){
      if(PLAIN[ch])changed=true;
      for(const c of PLAIN[ch]||ch){
        const k=Object.prototype.hasOwnProperty.call(Orhid.CHARS,c)&&Orhid.CHARS[c];
        if(k)keys.push((k.shift?MOD.ShiftLeft:0)|(k.alt?MOD.AltRight:0),HID[k.code]);
        else missing.add(c);
      }
    }
    return {keys:new Uint8Array(keys),missing:[...missing],changed};
  }
  const many=n=>n.toLocaleString("en")+(n===1?" character":" characters");
  function showTypingText(on){typing=on;$("pasteType").textContent=on?"Stop":"Type it";$("pasteBox").readOnly=on;$("pasteClear").disabled=on;}
  // sure: the button was pressed, so characters that cannot be typed are left out.
  function pasteText(text,sure){
    const box=$("pasteBox");
    if(text!==box.value)box.value=text;
    const {keys,missing,changed}=keysFor(text),total=keys.length/2;
    if(missing.length&&!sure){
      say("pasteMessage","Not typed yet. The keyboard has no key for: "+missing.slice(0,12).join(" ")+(missing.length>12?" and more":"")+". Press Type it to leave them out.","error");
      return;
    }
    if(!total){say("pasteMessage","There is nothing to type.","error");return;}
    transport.releaseAll();
    showTypingText(true);
    say("pasteMessage","Connecting to type "+many(total)+"…");
    Orhid.typeText(keys,Number($("pasteSpeed").value),
      count=>{say("pasteMessage","Typed "+count.toLocaleString("en")+" of "+many(total)+"…");},
      (error,count)=>{
        showTypingText(false);
                log("TEXT",{characters:count});
        if(error){say("pasteMessage",error+" Typed about "+count.toLocaleString("en")+" of "+many(total)+".","error");return;}
        box.value="";
        say("pasteMessage","Typed "+many(total)+"."+(changed?" Curly quotes, long dashes and similar became plain ones.":""),"good");
      });
  }
  $("pasteBox").addEventListener("paste",e=>{
    const text=e.clipboardData?e.clipboardData.getData("text/plain"):"";
    e.preventDefault();
    if(text&&!typing)pasteText(text);
  });
  $("pasteType").addEventListener("click",()=>{if(typing)Orhid.stopText();else pasteText($("pasteBox").value,true);});
  $("pasteClear").addEventListener("click",()=>{$("pasteBox").value="";say("pasteMessage","");});
  $("pasteSpeed").value=pref("paste-speed","0");
  $("pasteSpeed").addEventListener("change",e=>savePref("paste-speed",e.target.value));

  // Device API
  function say(id,text,kind){const el=$(id);el.textContent=text;el.className="msg"+(kind?" "+kind:"");}
  async function call(path,body){
    const response=await Orhid.api(path,body?{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify(body)}:{});
    let data={};try{data=await response.json();}catch{}
    if(!response.ok)throw Error(data.error||"The device answered with error "+response.status);
    return data;
  }
  function onForm(id,messageId,pendingText,action){
    $(id).addEventListener("submit",async e=>{
      e.preventDefault();say(messageId,pendingText);
      try{say(messageId,await action(),"good");}catch(err){say(messageId,err.message,"error");}
    });
  }
  let joining="",lastStatus="";
  async function refreshStatus(){
    try{
      const s=await call("/api/wifi/status"),name=s.ap_ssid||"Orhid";
      usbReady=s.usb!==false;showLink();
      $("deviceName").textContent=name;
      if(document.activeElement!==$("deviceNameInput"))$("deviceNameInput").value=name;
      $("wifiState").textContent=s.connected?s.ssid:s.connecting?"Connecting…":"Not connected";
      $("hotspotState").textContent=s.ap_enabled?name+", on":"Off while on Wi-Fi";
      const url=s.local_url||"http://orhid.local";$("deviceUrl").href=url;$("deviceUrl").textContent=url.replace("http://","");
      const temp=Number(s.temperature_c);
      $("deviceTemp").textContent=Number.isFinite(temp)?Math.round(temp)+" °C":"Unknown";
      $("deviceVersion").textContent=s.software_version||"Unknown";
      if(s.software_version){
        $("aboutVersion").textContent="Version "+s.software_version;
        $("aboutFeedback").href="mailto:hello@byaleksander.com?subject="+encodeURIComponent("Orhid "+s.software_version+" Feedback");
      }
      $("deviceSerial").textContent=s.serial_number||"Unknown";
      $("deviceMemory").textContent=Math.round(s.memory_used/1024)+" of "+Math.round(s.memory_total/1024)+" KB";
      if(document.activeElement!==$("wifiTxPower"))$("wifiTxPower").value=String(s.wifi_tx_power);
      $("setupWarning").hidden=!s.setup_required;
      if(joining&&s.connected&&s.ssid===joining){say("wifiMessage","Connected to "+joining+". Open the panel at "+url+" from that network.","good");joining="";}
      else if(joining&&s.connect_result===-1){say("wifiMessage","Could not join "+joining+". Check the password and signal.","error");joining="";}
      const key=[s.connected,s.ssid,s.ip].join("|");
      if(key!==lastStatus){lastStatus=key;log("NETWORK",{connected:s.connected,ssid:s.ssid||"",ip:s.ip||""});}
      if(!panel.hidden){
        const saved=(await call("/api/wifi/saved")).networks||[];
        $("savedNetworks").innerHTML=saved.map(n=>'<div class="net pair"><b>'+escapeHtml(n.ssid)+'</b><button class="btn" type="button" data-join="'+escapeHtml(n.ssid)+'">Join</button><button class="btn danger" type="button" data-forget="'+escapeHtml(n.ssid)+'">Forget</button></div>').join("")||"<p>None saved yet.</p>";
      }
    }catch{$("wifiState").textContent="Unavailable";}
  }
  function startJoin(ssid){joining=ssid;say("wifiMessage","Joining "+ssid+"… The hotspot turns off once the device is connected.");setTimeout(refreshStatus,1500);setTimeout(refreshStatus,5000);}
  $("scanWifi").addEventListener("click",async()=>{
    const button=$("scanWifi"),started=Date.now();
    button.disabled=true;say("wifiMessage","Scanning. The hotspot may drop for a moment.");
    try{
      let d=null,first=true;
      while(Date.now()-started<35000){
        try{d=await call("/api/wifi/scan"+(first?"?start=1":""));first=false;}catch{d=null;}
        if(d&&!d.scanning)break;
        await new Promise(r=>setTimeout(r,800));
      }
      if(!d||d.scanning)throw Error("The scan timed out. Try again.");
      if(d.error)throw Error(d.error);
      const seen=new Set(),nets=(d.networks||[]).filter(n=>n.ssid&&!seen.has(n.ssid)&&seen.add(n.ssid));
      $("wifiNetworks").innerHTML=nets.map(n=>'<div class="net" data-ssid="'+escapeHtml(n.ssid)+'"><div class="pair"><div><b>'+escapeHtml(n.ssid)+"</b><small>"+escapeHtml(n.security)+", "+Number(n.rssi)+' dBm</small></div><button class="btn" type="button" data-select="'+(n.secure?1:0)+'">Select</button></div><form hidden><input type="password" maxlength="63" autocomplete="off" aria-label="Password for '+escapeHtml(n.ssid)+'" placeholder="Password"><button class="btn primary">Join</button></form></div>').join("");
      say("wifiMessage",nets.length?"":"No networks found.");
    }catch(err){say("wifiMessage",err.message,"error");}
    button.disabled=false;
  });
  async function join(ssid,password){
    try{await call("/api/wifi/connect",{ssid,password});startJoin(ssid);}catch(err){say("wifiMessage",err.message,"error");}
  }
  $("wifiNetworks").addEventListener("click",e=>{
    const b=e.target.closest("[data-select]");if(!b)return;
    const net=b.closest(".net");
    if(b.dataset.select==="0"){join(net.dataset.ssid,"");return;}
    const form=net.querySelector("form");form.hidden=!form.hidden;if(!form.hidden)form.querySelector("input").focus();
  });
  $("wifiNetworks").addEventListener("submit",e=>{e.preventDefault();join(e.target.closest(".net").dataset.ssid,e.target.querySelector("input").value);e.target.hidden=true;});
  $("savedNetworks").addEventListener("click",async e=>{
    const b=e.target.closest("button");if(!b)return;
    try{
      if(b.dataset.join!=null){await call("/api/wifi/connect-saved",{ssid:b.dataset.join});startJoin(b.dataset.join);}
      else{await call("/api/wifi/forget",{ssid:b.dataset.forget});say("wifiMessage","Forgot "+b.dataset.forget+".");refreshStatus();}
    }catch(err){say("wifiMessage",err.message,"error");}
  });
  onForm("apPasswordForm","apMessage","Saving…",async()=>{
    await call("/api/device/ap-password",{current:$("apPasswordCurrent").value,password:$("apPasswordInput").value});
    $("apPasswordForm").reset();refreshStatus();return "Saved. Rejoin the hotspot with the new password.";
  });
  onForm("controlPasswordForm","controlMessage","Saving…",async()=>{
    const password=$("controlPasswordInput").value;
    await call("/api/device/password",{current:$("controlPasswordCurrent").value,password});
    Orhid.setSecret(password);$("controlPasswordForm").reset();refreshStatus();return "Saved. Other browsers need the new password.";
  });
  onForm("deviceNameForm","nameMessage","Saving…",async()=>{
    const name=$("deviceNameInput").value.trim();
    await call("/api/device/name",{name});$("deviceName").textContent=name;return "Saved. The hotspot now uses this name.";
  });
  $("wifiTxPower").addEventListener("change",async e=>{
    try{await call("/api/wifi/power",{power:Number(e.target.value)});say("powerMessage","Applied.","good");}catch(err){say("powerMessage",err.message,"error");}
  });
  // Updates from GitHub. The device does the work; this page only follows it.
  let updateTimer=0,updateFrom="",updateLost=0;
  const wantVersion=()=>$("updateInstall").dataset.version||"";
  function showUpdate(s){
    const working=s.state==="checking"||s.state==="installing"||s.state==="restarting";
    $("updateCheck").disabled=working;
    $("updateInstall").hidden=s.state!=="available";
    if(s.latest){$("updateInstall").textContent="Install "+s.latest;$("updateInstall").dataset.version=s.latest;}
    $("githubKey").placeholder=s.key_saved?"Saved on the device":"Only for a private repository";
    $("githubKeyRemove").hidden=!s.key_saved;
    const text={checking:"Checking "+s.repo+"…",current:"Version "+s.version+" is up to date.",available:"Version "+s.latest+" is available. You have "+s.version+".",installing:"Installing "+s.latest+"… "+s.progress+"%. Keep the device plugged in.",restarting:"Installed. Restarting…",error:s.message}[s.state]||"";
    say("updateMessage",text,s.state==="error"?"error":s.state==="current"||s.state==="available"?"good":"");
    return working;
  }
  async function followUpdate(){
    clearTimeout(updateTimer);
    try{
      const s=await Promise.race([call("/api/update"),new Promise((_,no)=>setTimeout(()=>no(Error("The device did not answer.")),5000))]);
      if(updateFrom&&s.version!==updateFrom){say("updateMessage","Updated to "+s.version+". Reloading…","good");setTimeout(()=>location.reload(),1000);return;}
      // Back after a restart, still on the old version.
      if(updateFrom&&s.state==="idle"){updateFrom="";$("updateCheck").disabled=false;say("updateMessage","The device restarted but still runs "+s.version+". Try again.","error");return;}
      updateLost=0;
      if(s.state==="error")updateFrom="";
      if(!showUpdate(s))return;
    }catch(err){
      // Requests fail while the device restarts.
      if(!updateFrom||++updateLost>40){updateFrom="";$("updateCheck").disabled=false;say("updateMessage",err.message,"error");return;}
      say("updateMessage","Waiting for the device to come back…");
    }
    updateTimer=setTimeout(followUpdate,1500);
  }
  async function startUpdate(path){
    $("updateCheck").disabled=true;$("updateInstall").hidden=true;
    try{await call(path,{});followUpdate();}
    catch(err){updateFrom="";$("updateCheck").disabled=false;say("updateMessage",err.message,"error");}
  }
  $("updateCheck").addEventListener("click",()=>startUpdate("/api/update/check"));
  $("updateInstall").addEventListener("click",()=>{updateFrom=$("deviceVersion").textContent;updateLost=0;log("UPDATE",{version:wantVersion()});startUpdate("/api/update/install");});
  async function saveGithubKey(key){
    await call("/api/update/key",{key});
    $("githubKeyForm").reset();followUpdate();
    return key?"Saved on the device.":"Removed.";
  }
  onForm("githubKeyForm","githubKeyMessage","Saving…",async()=>{
    const key=$("githubKey").value.trim();
    if(!key)throw Error("Paste a key first.");
    return saveGithubKey(key);
  });
  $("githubKeyRemove").addEventListener("click",async()=>{
    try{say("githubKeyMessage",await saveGithubKey(""),"good");}catch(err){say("githubKeyMessage",err.message,"error");}
  });
  $("otaButton").addEventListener("click",async()=>{
    const file=$("otaFile").files[0];
    if(!file){say("otaMessage","Choose a firmware.bin file first.","error");return;}
    try{
      const xhr=await Orhid.upload("/api/ota?target=firmware",file,p=>say("otaMessage","Uploading… "+Math.round(p*100)+"%"));
      let d={};try{d=JSON.parse(xhr.responseText);}catch{}
      if(xhr.status<200||xhr.status>299)throw Error(d.error||"The update failed with error "+xhr.status);
      say("otaMessage","Installed. The device is restarting; refresh this page in a few seconds.","good");
    }catch(err){say("otaMessage",err.message,"error");}
  });
  onForm("resetForm","resetMessage","Erasing…",async()=>{
    await call("/api/device/factory-reset",{current:$("resetPassword").value});Orhid.setSecret("");
    return "Erased. The device is restarting.";
  });
  function setTheme(theme){document.documentElement.dataset.theme=theme;$("themeColor").content=theme==="light"?"#f7f7f5":"#161718";$("themeSelect").value=theme;}
  setTheme(pref("theme","dark"));
  $("themeSelect").addEventListener("change",e=>{savePref("theme",e.target.value);setTheme(e.target.value);});
  showLink();refreshStatus();setInterval(refreshStatus,15000);
})();
