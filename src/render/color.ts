export interface Rgb {
  r: number;
  g: number;
  b: number;
}

// Tanner Helland 色温近似算法，输入单位 K，输出 0..255 RGB
export function colorTempToRgb(kelvin: number): Rgb {
  const temp = kelvin / 100;
  let r: number;
  let g: number;
  let b: number;

  if (temp <= 66) {
    r = 255;
    g = 99.4708025861 * Math.log(temp) - 161.1195681661;
    b = temp <= 19 ? 0 : 138.5177312231 * Math.log(temp - 10) - 305.0447927307;
  } else {
    r = 329.698727446 * Math.pow(temp - 60, -0.1332047592);
    g = 288.1221695283 * Math.pow(temp - 60, -0.0755148492);
    b = 255;
  }

  const clamp = (value: number) => Math.max(0, Math.min(255, Math.round(value)));
  return { r: clamp(r), g: clamp(g), b: clamp(b) };
}

export function colorTempToCss(kelvin: number, alpha = 1): string {
  const { r, g, b } = colorTempToRgb(kelvin);
  return alpha === 1 ? `rgb(${r},${g},${b})` : `rgba(${r},${g},${b},${alpha})`;
}

export function contrastText(rgb: Rgb): string {
  const luminance = (0.2126 * rgb.r + 0.7152 * rgb.g + 0.0722 * rgb.b) / 255;
  return luminance > 0.55 ? '#101820' : '#f4f7fb';
}
