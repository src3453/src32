// Audio worklet: plays the interleaved 48 kHz stereo blocks the emulator
// worker sends. Holds at most MAX_FRAMES so that the delay stays short.
const MAX_FRAMES = 6000;
/** Queued before playing starts, or starts again after running dry. */
const START_FRAMES = 2400;

registerProcessor('cpt32-audio', class extends AudioWorkletProcessor {
  constructor() {
    super();
    this.blocks = [];
    this.queued = 0;
    this.position = 0;
    this.playing = false;
    this.port.onmessage = ({ data: port }) => {
      port.onmessage = ({ data }) => {
        this.blocks.push(data);
        this.queued += data.length / 2;
        while (this.queued > MAX_FRAMES) this.#drop();
      };
    };
  }

  #drop() {
    this.queued -= this.blocks.shift().length / 2 - this.position;
    this.position = 0;
  }

  process(_, [[left, right = left]]) {
    if (!this.playing && this.queued < START_FRAMES) return true;
    this.playing = true;
    for (let i = 0; i < left.length; i++) {
      if (!this.blocks.length) {
        this.playing = false;
        break;
      }
      left[i] = this.blocks[0][this.position * 2];
      right[i] = this.blocks[0][this.position * 2 + 1];
      this.position++;
      this.queued--;
      if (this.position * 2 === this.blocks[0].length) {
        this.blocks.shift();
        this.position = 0;
      }
    }
    return true;
  }
});
