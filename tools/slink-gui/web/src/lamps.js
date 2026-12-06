// One RX (green) and TX (orange) lamp for the serial line and for each SLINK
// channel. The server sends running counts; a lamp lights while its count grows.
const HOLD = 160; // ms: longer than the server's 100 ms, so steady traffic is steady light

const lamps = new Map(); // name -> { item, tx, rx }
const seen = new Map(); // name -> [tx, rx]

function lamp(kind) {
  const element = document.createElement('i');
  element.className = `lamp ${kind}`;
  return element;
}

function create(name) {
  const item = document.createElement('li');
  const entry = { item, rx: lamp('rx'), tx: lamp('tx') };
  item.append(entry.rx, entry.tx, name);
  document.querySelector('#lamps ul').append(item);
  lamps.set(name, entry);
  return entry;
}

function light(element) {
  element.classList.add('on');
  clearTimeout(element.timer);
  element.timer = setTimeout(() => element.classList.remove('on'), HOLD);
}

export function showTraffic(traffic, status) {
  for (const [name, [tx, rx]] of Object.entries(traffic)) {
    const entry = lamps.get(name) ?? create(name);
    const before = seen.get(name);
    // Nothing lights for the first report: those counts are from the past.
    if (before && tx > before[0]) light(entry.tx);
    if (before && rx > before[1]) light(entry.rx);
    seen.set(name, [tx, rx]);
    entry.item.title = `${name}: TX ${tx.toLocaleString()} / RX ${rx.toLocaleString()} ${name === 'UART' ? 'byte' : 'フレーム'}`;
    // Dimmed: not carried by the line as it is now.
    const used = status.running && (name === 'UART' || status.channels.includes(name));
    entry.item.classList.toggle('unused', !used);
  }
}
