// Cuts a square out of a picture, as a small PNG file for an icon.

/// What icons consist of. The server takes no other size.
export const ICON_SIZE = 64;

export interface Picture {
  image: HTMLImageElement;
  /// Ends the use of the memory behind `image`.
  release: () => void;
}

export interface Cut {
  /// From 0, where all of the picture is visible, to 1.
  zoom: number;
  /// How far the picture is moved from the middle, in widths of the square.
  x: number;
  y: number;
}

/// Reads a file. Parts of a symbol that take the color of the text around them get `color`.
export async function readPicture(file: Blob, color: string): Promise<Picture> {
  const source = file.type === "image/svg+xml" ? drawing(await file.text(), color) : file;
  const url = URL.createObjectURL(source);
  const image = new Image();
  image.src = url;
  try {
    await image.decode();
    if (!image.naturalWidth || !image.naturalHeight) throw new Error("no size");
  } catch (e) {
    URL.revokeObjectURL(url);
    throw e;
  }
  return { image, release: () => URL.revokeObjectURL(url) };
}

/// Browsers draw an SVG only with a size of its own, which many do not have.
function drawing(text: string, color: string): Blob {
  const root = new DOMParser().parseFromString(text, "image/svg+xml").documentElement;
  const box = (root.getAttribute("viewBox") ?? "").split(/[\s,]+/).map(Number);
  const [width, height] = box.length === 4 && box[2]! > 0 && box[3]! > 0 ? [box[2]!, box[3]!] : [1, 1];
  const scale = 512 / Math.max(width, height);
  if (root.hasAttribute("viewBox") || !root.hasAttribute("width") || !root.hasAttribute("height")) {
    root.setAttribute("width", String(width * scale));
    root.setAttribute("height", String(height * scale));
  }
  root.setAttribute("color", color);
  return new Blob([new XMLSerializer().serializeToString(root)], { type: "image/svg+xml" });
}

/// Width and height in widths of the square.
function sizeOf({ image }: Picture, zoom: number) {
  const { naturalWidth: w, naturalHeight: h } = image;
  const all = 1 / Math.max(w, h);
  const most = 4 / Math.min(w, h);
  const scale = all * (most / all) ** zoom;
  return { width: w * scale, height: h * scale };
}

/// The zoom at which the picture just fills the square.
export function filling({ image }: Picture): number {
  const { naturalWidth: w, naturalHeight: h } = image;
  const ratio = Math.max(w, h) / Math.min(w, h);
  return Math.log(ratio) / Math.log(4 * ratio);
}

/// The same cut without empty space that moving the picture would not need.
export function within(picture: Picture, cut: Cut): Cut {
  const { width, height } = sizeOf(picture, cut.zoom);
  const limit = (value: number, size: number) => {
    const most = Math.abs(size - 1) / 2;
    return Math.min(most, Math.max(-most, value));
  };
  return { zoom: cut.zoom, x: limit(cut.x, width), y: limit(cut.y, height) };
}

export function draw(canvas: HTMLCanvasElement, picture: Picture, cut: Cut) {
  const context = canvas.getContext("2d")!;
  const side = canvas.width;
  const { width, height } = sizeOf(picture, cut.zoom);
  context.clearRect(0, 0, side, side);
  context.imageSmoothingQuality = "high";
  context.drawImage(
    picture.image,
    (0.5 + cut.x - width / 2) * side,
    (0.5 + cut.y - height / 2) * side,
    width * side,
    height * side,
  );
}

/// The finished icon in Base64.
export async function iconOf(picture: Picture, cut: Cut): Promise<string> {
  const canvas = document.createElement("canvas");
  canvas.width = canvas.height = ICON_SIZE;
  draw(canvas, picture, cut);
  const blob = await new Promise<Blob | null>((done) => canvas.toBlob(done, "image/png"));
  const bytes = new Uint8Array(await blob!.arrayBuffer());
  return btoa(Array.from(bytes, (byte) => String.fromCharCode(byte)).join(""));
}
