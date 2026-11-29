// audio.output – Web: AudioWorklet statt des veralteten ScriptProcessorNode.
// Als --js-library gelinkt (js_libraries im Katalog).
//
// Ohne SharedArrayBuffer (also ohne COOP/COEP-Header): Der Worklet-Prozessor
// hält eine kleine Schlange fertiger Blöcke. Wird sie kürzer als zwei Blöcke,
// bittet er den Hauptthread über seinen MessagePort um den nächsten. Der
// Hauptthread ruft render() der App und schickt den Block zurück (übertragen,
// nicht kopiert). Latenz: etwa zwei Blöcke plus die 128 Frames des Worklets.
addToLibrary({
  nhal_web_audio_open__deps: ["$nhalAudioWorklet"],
  nhal_web_audio_open: function (stream, rate, channels, frames, buffer) {
      const AC = globalThis.AudioContext || globalThis.webkitAudioContext;
      if (!AC) return -1;
      let ctx;
      try { ctx = rate > 0 ? new AC({ sampleRate: rate }) : new AC(); } catch (e) { return -2; }
      if (!ctx.audioWorklet) { ctx.close(); return -3; }
      const t = (globalThis.nhalAudio = globalThis.nhalAudio || { next: 1, streams: {} });
      const id = t.next++;
      const s = { ctx: ctx, node: null, started: false, failed: false, frames: frames };
      t.streams[id] = s;
      const url = URL.createObjectURL(new Blob([nhalAudioWorklet], { type: "text/javascript" }));
      ctx.audioWorklet.addModule(url).then(() => {
          URL.revokeObjectURL(url);
          if (t.streams[id] !== s) return;
          s.node = new AudioWorkletNode(ctx, "nhal-output", {
              numberOfInputs: 0, numberOfOutputs: 1, outputChannelCount: [channels],
              processorOptions: { channels: channels, frames: frames, target: frames * 2 }
          });
          s.node.port.onmessage = () => {
              if (t.streams[id] !== s) return;
              _nhal_web_audio_render(stream, frames);
              const base = buffer >> 2;
              const block = HEAPF32.slice(base, base + frames * channels);
              s.node.port.postMessage(block, [block.buffer]);
          };
          if (s.started) { s.node.connect(ctx.destination); ctx.resume(); }
      }, (e) => { s.failed = true; console.error("nhal audio.output: AudioWorklet ließ sich nicht laden: " + e); });
      if (typeof document !== "undefined") {
          const resume = () => { if (t.streams[id] === s && s.started) ctx.resume(); };
          document.addEventListener("pointerdown", resume, { passive: true });
          document.addEventListener("keydown", resume, { passive: true });
      }
      return id;
  },

  // String-Werte gibt Emscripten als Code aus – deshalb als JSON-Text.
  $nhalAudioWorklet: JSON.stringify(`
class NhalOutput extends AudioWorkletProcessor {
  constructor(options) {
    super();
    const o = options.processorOptions;
    this.channels = o.channels; this.frames = o.frames; this.target = o.target;
    this.queue = []; this.pos = 0; this.pending = 0;
    this.port.onmessage = (e) => { this.queue.push(e.data); this.pending--; };
  }
  process(inputs, outputs) {
    const out = outputs[0];
    const n = out[0].length, ch = this.channels;
    let i = 0;
    while (i < n && this.queue.length) {
      const b = this.queue[0];
      const take = Math.min(n - i, this.frames - this.pos);
      for (let c = 0; c < out.length; ++c) {
        const d = out[c], sc = c < ch ? c : ch - 1;
        for (let k = 0; k < take; ++k) d[i + k] = b[(this.pos + k) * ch + sc];
      }
      i += take; this.pos += take;
      if (this.pos >= this.frames) { this.queue.shift(); this.pos = 0; }
    }
    let have = this.queue.length * this.frames - this.pos + this.pending * this.frames;
    while (have < this.target) { this.port.postMessage(0); this.pending++; have += this.frames; }
    return true;
  }
}
registerProcessor("nhal-output", NhalOutput);
`),
});
