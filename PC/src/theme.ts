/* The look's values (tokens.css) for what is drawn on a canvas or in 3D. */

/** a colour or font of tokens.css by its name, such as token('accent') */
export const token = (name: string) => getComputedStyle(document.documentElement).getPropertyValue(`--gg-${name}`).trim();
/** a colour of tokens.css as a number, for Three.js */
export const tokenHex = (name: string) => parseInt(token(name).slice(1), 16);

const redraws = new Set<() => void>();
let fontReady = false;
void document.fonts.load('600 20px "GG Display"').then(() => {
  fontReady = true;
  for (const redraw of redraws) redraw();
  redraws.clear();
});
/** Draw text on a canvas now, and once more when the goggles' font has loaded. */
export function drawWithFont(redraw: () => void) {
  redraw();
  if (!fontReady) redraws.add(redraw);
}

/** A name on a plate, as over the gates in the goggles, with the apps' cut corners: dark glass with an outline in the gate's colour. */
export function drawPlate(canvas: HTMLCanvasElement, text: string, ink: string, outline: string) {
  const ctx = canvas.getContext('2d')!, w = canvas.width, h = canvas.height;
  ctx.clearRect(0, 0, w, h);
  ctx.font = `600 ${Math.round(h * .5)}px ${token('display')}`;
  const width = Math.min(w - 6, ctx.measureText(text).width + h * .5), line = h * .055;
  ctx.beginPath();
  const left = (w - width) / 2, right = left + width, top = h * .1, bottom = h * .9, cut = h * .2;
  ctx.moveTo(left + cut, top);
  ctx.lineTo(right, top);
  ctx.lineTo(right, bottom - cut);
  ctx.lineTo(right - cut, bottom);
  ctx.lineTo(left, bottom);
  ctx.lineTo(left, top + cut);
  ctx.closePath();
  ctx.fillStyle = 'rgba(12, 16, 20, .8)';
  ctx.fill();
  ctx.lineWidth = line;
  ctx.strokeStyle = outline;
  ctx.stroke();
  ctx.fillStyle = ink;
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';
  ctx.fillText(text, w / 2, h * .53, w - h * .3);
}
