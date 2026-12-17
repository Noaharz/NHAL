// audio.input – Web: getUserMedia → MediaStreamSource → AudioWorklet.
// Als --js-library gelinkt (js_libraries im Katalog).
//
// permission: 0 offen, 1 erlaubt, 2 abgelehnt (wie nhal_audio_permission).
// Zustand einer Aufnahme: 1 startet, 2 läuft, 3 weg (wie nhal_audio_input_state).
addToLibrary({
  $nhalInput: { permission: 0, asking: false, devices: [], next: 1, streams: {}, refresh: null, status: null },

  nhal_web_input_init__deps: ["$nhalInput"],
  nhal_web_input_init: function () {
      const md = globalThis.navigator && navigator.mediaDevices;
      if (!md || !md.getUserMedia || !globalThis.AudioContext || !globalThis.AudioWorkletNode) return 0;
      const t = nhalInput;
      t.permission = 0; t.asking = false; t.devices = [];
      t.refresh = () => {
          md.enumerateDevices().then((all) => {
              // Ohne Erlaubnis nennt der Browser nur leere Platzhalter ohne ID.
              t.devices = all.filter((d) => d.kind === "audioinput" && d.deviceId);
          }, () => {});
      };
      t.refresh();
      md.addEventListener("devicechange", t.refresh);
      if (navigator.permissions) {
          navigator.permissions.query({ name: "microphone" }).then((p) => {
              if (!t.refresh) return;
              const read = () => {
                  t.permission = p.state === "granted" ? 1 : p.state === "denied" ? 2 : 0;
                  t.refresh();
              };
              t.status = p;
              p.onchange = read;
              // Hat request_permission schon eine Antwort, gilt die.
              if (t.permission === 0) read();
          }, () => {});
      }
      return 1;
  },

  nhal_web_input_exit__deps: ["$nhalInput"],
  nhal_web_input_exit: function () {
      if (nhalInput.refresh) navigator.mediaDevices.removeEventListener("devicechange", nhalInput.refresh);
      if (nhalInput.status) nhalInput.status.onchange = null;
      nhalInput.refresh = nhalInput.status = null;
  },

  nhal_web_input_permission__deps: ["$nhalInput"],
  nhal_web_input_permission: () => nhalInput.permission,

  nhal_web_input_request__deps: ["$nhalInput"],
  nhal_web_input_request: function () {
      const t = nhalInput;
      if (t.asking) return;
      t.asking = true;
      navigator.mediaDevices.getUserMedia({ audio: true }).then((stream) => {
          stream.getTracks().forEach((k) => k.stop()); // nur gefragt, noch nicht aufnehmen
          t.asking = false;
          t.permission = 1;
          if (t.refresh) t.refresh();
      }, (e) => {
          t.asking = false;
          // Kein Gerät ist keine Ablehnung; weggeklickt ohne Antwort bleibt je nach Browser offen.
          if (e.name === "NotAllowedError" && (!t.status || t.status.state !== "prompt")) t.permission = 2;
      });
  },

  nhal_web_input_count__deps: ["$nhalInput"],
  nhal_web_input_count: () => nhalInput.devices.length,

  nhal_web_input_device__deps: ["$nhalInput", "$stringToUTF8"],
  nhal_web_input_device: function (index, id, name, cap) {
      const d = nhalInput.devices[index];
      stringToUTF8(d ? d.deviceId : "", id, cap);
      stringToUTF8(d ? d.label : "", name, cap);
      if (!d) return 0;
      // Chrome nennt das Standardgerät "default", andere Browser stellen es an den Anfang.
      return nhalInput.devices.some((k) => k.deviceId === "default") ? +(d.deviceId === "default") : +(index === 0);
  },

  nhal_web_input_start__deps: ["$nhalInput", "$nhalCaptureWorklet", "$UTF8ToString"],
  nhal_web_input_start: function (capture, rate, channels, frames, block, device) {
      const t = nhalInput, id = t.next++;
      const s = { state: 1, ctx: null, media: null, node: null, resume: null };
      t.streams[id] = s;
      const audio = { echoCancellation: false, noiseSuppression: false, autoGainControl: false, channelCount: { ideal: channels } };
      if (device) audio.deviceId = { exact: UTF8ToString(device) };
      const alive = () => t.streams[id] === s;
      (async () => {
          s.ctx = new AudioContext({ sampleRate: rate });
          s.resume = () => { if (alive()) s.ctx.resume(); };
          if (typeof document !== "undefined") {
              document.addEventListener("pointerdown", s.resume, { passive: true });
              document.addEventListener("keydown", s.resume, { passive: true });
          }
          const url = URL.createObjectURL(new Blob([nhalCaptureWorklet], { type: "text/javascript" }));
          try { await s.ctx.audioWorklet.addModule(url); } finally { URL.revokeObjectURL(url); }
          if (!alive()) return;
          const media = await navigator.mediaDevices.getUserMedia({ audio: audio });
          if (!alive()) { media.getTracks().forEach((k) => k.stop()); return; }
          s.media = media;
          media.getAudioTracks()[0].onended = () => { if (alive()) s.state = 3; };
          s.node = new AudioWorkletNode(s.ctx, "nhal-input", {
              numberOfInputs: 1, numberOfOutputs: 0, channelCount: channels, channelCountMode: "explicit",
              channelInterpretation: "speakers", processorOptions: { channels: channels, frames: frames }
          });
          s.node.port.onmessage = (e) => {
              if (!alive()) return;
              if (s.state === 1) s.state = 2;
              HEAPF32.set(e.data, block >> 2);
              _nhal_web_input_push(capture);
          };
          s.ctx.createMediaStreamSource(media).connect(s.node);
          await s.ctx.resume();
      })().catch((e) => {
          if (!alive()) return;
          console.error("nhal audio.input: " + e);
          if (s.media) s.media.getTracks().forEach((k) => k.stop());
          s.state = 3;
      });
      return id;
  },

  nhal_web_input_state__deps: ["$nhalInput"],
  nhal_web_input_state: (id) => (nhalInput.streams[id] ? nhalInput.streams[id].state : 0),

  nhal_web_input_stop__deps: ["$nhalInput"],
  nhal_web_input_stop: function (id) {
      const s = nhalInput.streams[id];
      if (!s) return;
      delete nhalInput.streams[id];
      if (s.node) { s.node.port.onmessage = null; s.node.disconnect(); }
      if (s.media) s.media.getTracks().forEach((k) => { k.onended = null; k.stop(); });
      if (s.resume && typeof document !== "undefined") {
          document.removeEventListener("pointerdown", s.resume);
          document.removeEventListener("keydown", s.resume);
      }
      if (s.ctx) s.ctx.close().catch(() => {});
  },

  // String-Werte gibt Emscripten als Code aus – deshalb als JSON-Text.
  $nhalCaptureWorklet: JSON.stringify(`
class NhalInput extends AudioWorkletProcessor {
  constructor(options) {
    super();
    const o = options.processorOptions;
    this.channels = o.channels; this.frames = o.frames; this.pos = 0;
    this.block = new Float32Array(this.frames * this.channels);
  }
  process(inputs) {
    const input = inputs[0], ch = this.channels;
    if (!input.length) return true;
    for (let i = 0; i < input[0].length; ++i) {
      for (let c = 0; c < ch; ++c) this.block[this.pos * ch + c] = input[c < input.length ? c : 0][i];
      if (++this.pos === this.frames) {
        this.port.postMessage(this.block, [this.block.buffer]);
        this.block = new Float32Array(this.frames * ch);
        this.pos = 0;
      }
    }
    return true;
  }
}
registerProcessor("nhal-input", NhalInput);
`),
});
