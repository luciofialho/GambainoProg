'use strict';

// Web copy of the 480 x 320 TFT main screen (Povoto_UI.cpp screenData).
// Everything is drawn in TFT pixel coordinates; the canvas is scaled as a
// whole to fit the window, up to 960 x 640. Graphs open the /graphs page on
// the matching tab.
(() => {
  const W = 480;
  const H = 320;
  const MAX_SCALE = 2; // 960 x 640 on large screens
  const STATUS_MS = 3000;
  const canvas = document.getElementById('screen');
  const page = document.getElementById('page');
  const back = document.getElementById('back');
  const menu = document.getElementById('menu');
  const statsButton = document.getElementById('stats');
  const updated = document.getElementById('updated');
  const siteText = document.getElementById('site');
  const ageText = document.getElementById('age');
  const ctx = canvas.getContext('2d');

  const rgb = (r, g, b) => `rgb(${r},${g},${b})`;
  const WHITE = '#fff';
  const BLACK = '#000';
  const YELLOW = '#ff0';
  const LIGHTGREY = rgb(214, 210, 214);
  const DARKGREY = rgb(123, 125, 123);
  const GREEN = '#0f0';

  // ---------------------------------------------------------------- fonts
  // Swiss 911 GFX fonts (include/Swiss_911_Extra_Compressed_Regular*pt7b.h):
  // height of '0', xAdvance of '0' and the font's max ascent, in TFT pixels.
  const GFX = {
    7: [10, 5, 10], 10: [15, 7, 15], 12: [17, 9, 17],
    16: [25, 12, 25], 18: [27, 13, 27], 72: [106, 54, 112],
  };
  let gfxFamily = '"Arial Narrow", Arial, sans-serif';
  let digitHeightPerPx = 0.72;
  let digitAdvancePerPx = 0.45;
  const LEFT = 0;
  const CENTER = 1;
  const RIGHT = 2;
  // TFT_eSPI built-in font 2 (16 px): WiFi status and calibration panel.
  const FONT2 = '13px Arial, Helvetica, sans-serif';

  function calibrateGfx() {
    ctx.save();
    ctx.font = `100px ${gfxFamily}`;
    const m = ctx.measureText('0');
    const height = m.actualBoundingBoxAscent + m.actualBoundingBoxDescent;
    if (height > 0) digitHeightPerPx = height / 100;
    if (m.width > 0) digitAdvancePerPx = m.width / 100;
    ctx.restore();
  }

  // Sets the GFX font and returns its horizontal stretch and max ascent.
  function useGfx(pt) {
    const [digitHeight, digitAdvance, ascent] = GFX[pt];
    const px = digitHeight / digitHeightPerPx;
    ctx.font = `${px}px ${gfxFamily}`;
    return { stretch: digitAdvance / (digitAdvancePerPx * px), ascent };
  }

  function drawGfx(text, pt, x, baseline, align, color) {
    ctx.save();
    const { stretch } = useGfx(pt);
    ctx.textAlign = 'left';
    ctx.textBaseline = 'alphabetic';
    ctx.fillStyle = color;
    const width = ctx.measureText(text).width * stretch;
    const left = align === CENTER ? x - width / 2 : align === RIGHT ? x - width : x;
    ctx.translate(left, baseline);
    ctx.scale(stretch, 1);
    ctx.fillText(text, 0, 0);
    ctx.restore();
  }

  // Povoto_UI.cpp textOut(): y is the middle of the string's real height.
  // With `reference` the height of that text is used instead (rows of texts
  // that must share one baseline, e.g. '0').
  function textOut(align, pt, x, y, text, color, reference) {
    ctx.save();
    const { ascent } = useGfx(pt);
    const m = ctx.measureText(reference || text);
    const realHeight = Math.round(m.actualBoundingBoxAscent + m.actualBoundingBoxDescent);
    ctx.restore();
    const top = y - Math.trunc(realHeight / 2);
    drawGfx(text, pt, x, top + ascent, align, color);
  }

  // TFT_eSPI drawString with a GFX font and TL datum.
  function gfxString(text, pt, x, y, color) {
    drawGfx(text, pt, x, y + GFX[pt][2], LEFT, color);
  }

  // Built-in fonts: datum is two letters as in TFT_eSPI (TL, MR, MC ...).
  function glcd(text, font, x, y, datum, color) {
    ctx.save();
    ctx.font = font;
    ctx.fillStyle = color;
    ctx.textBaseline = datum[0] === 'T' ? 'top' : 'middle';
    ctx.textAlign = datum[1] === 'L' ? 'left' : datum[1] === 'R' ? 'right' : 'center';
    ctx.fillText(text, x, datum[0] === 'T' ? y + 2 : y);
    ctx.restore();
  }

  // ------------------------------------------------------------ primitives
  function fillRect(x, y, w, h, color) {
    ctx.fillStyle = color;
    ctx.fillRect(x, y, w, h);
  }

  // ------------------------------------------------------------- state
  // Nothing but "Loading..." until the background and the first status have
  // arrived (or failed), so the numbers never show without the screen.
  let backgroundSettled = false;
  let firstPollDone = false;
  const background = new Image();
  background.onload = background.onerror = () => {
    backgroundSettled = true;
    render();
  };
  background.src = 'LCars.bmp';

  let status = null;
  let online = false;
  // Statistics view (icon at the top right); the page always opens without it,
  // and the view always opens on its first page.
  let showStats = false;
  let statsPage = 0;

  // ----------------------------------------------------------- main screen
  function drawWifi() {
    // The cloud shows the data age below the screen instead.
    if (status && typeof status.updated === 'string') return;
    const text = !online ? 'No connection to Povoto' : status ? status.wifiText : '';
    if (text) {
      fillRect(W - 180, H - 32, 180, 32, BLACK);
      glcd(text, FONT2, W - 5, H - 32 + 9, 'TR', WHITE);
      return;
    }
    const bars = status ? status.wifiBars : 0;
    for (let i = 0; i < 4; ++i) {
      const barHeight = 3 + i * 3;
      fillRect(W - 8 - (3 - i) * 5, H - 6 - barHeight, 3, barHeight,
               i < bars ? GREEN : DARKGREY);
    }
  }

  function drawCalibration() {
    const lines = status && status.calibration;
    if (!lines || !lines[0]) return;
    fillRect(10, 2, 460, 66, BLACK);
    for (let i = 0; i < 3; ++i) glcd(lines[i] || '', FONT2, 16, 5 + i * 20 - 2, 'TL', WHITE);
  }

  function drawMain() {
    fillRect(0, 0, W, H, BLACK);
    if (background.complete && background.naturalWidth) ctx.drawImage(background, 0, 0);
    const s = status;
    if (s) {
      textOut(CENTER, 12, 86, 21, s.batchNumber, WHITE);
      textOut(CENTER, 10, 168, 16, s.batchDate, LIGHTGREY);
      textOut(CENTER, 72, 63, 150, s.povotoNum, LIGHTGREY);
      textOut(CENTER, 16, 343, 27, s.batchName, rgb(238, 214, 157));
      textOut(LEFT, 12, 320, 176, s.ogLabel, BLACK);

      textOut(CENTER, 18, 170, 105, s.temperature, WHITE);
      gfxString('o', 7, 162, 128, WHITE);
      gfxString('C', 12, 170, 128, WHITE);
      // No targets (Off): no labels either, as on the TFT.
      if (s.tempTarget) textOut(LEFT, 12, 320, 104, 'Target', BLACK);
      textOut(RIGHT, 12, 304, 104, s.tempTarget, YELLOW);
      if (s.slowTarget) textOut(LEFT, 12, 320, 132, 'Slow target', BLACK);
      textOut(RIGHT, 12, 304, 132, s.slowTarget, YELLOW);

      textOut(CENTER, 18, 170, 259, s.pressure, WHITE);
      textOut(CENTER, 12, 170, 284, 'bar', WHITE);
      if (s.pressureTarget) textOut(LEFT, 12, 320, 245, 'Target', BLACK);
      textOut(RIGHT, 12, 304, 245, s.pressureTarget, YELLOW);
      textOut(LEFT, 12, 320, 273, s.co2Label, BLACK);
      textOut(RIGHT, 12, 304, 273, s.co2Mass, YELLOW);

      textOut(CENTER, 18, 170, 179, s.volume, WHITE);
      textOut(CENTER, 12, 170, 204, 'liters', WHITE);
      textOut(RIGHT, 12, 304, 176, s.sg, YELLOW);
      // No ABV (Off, no batch): no label either, as on the TFT.
      if (s.abv) textOut(LEFT, 12, 320, 204, '% ABV', BLACK);
      textOut(RIGHT, 12, 304, 204, s.abv, YELLOW);
      if (statsShown()) drawStats(s.stats);
    }
    drawWifi();
    drawCalibration();
  }

  // ------------------------------------------------------------ statistics
  // Replaces everything to the right of the value blocks (icons, targets,
  // labels and the dividers between the blocks) with a panel of batch
  // counters in two pages: same font and spacing on every row, numbers
  // aligned right; an arrow at the bottom goes to the other page.
  const LABEL = rgb(238, 214, 157);
  const UNIT = LIGHTGREY;
  // The purple bar on the left, x = 208..217 with its anti-aliased edges
  // (sampled from LCars.bmp), redrawn unbroken over the orange dividers.
  const PURPLE_BAR = [[208, rgb(31, 31, 55)], [209, rgb(134, 134, 223)], [210, rgb(153, 153, 255)],
                      [216, rgb(144, 144, 238)], [217, rgb(60, 60, 101)]];
  const STATS_LEFT = 226;
  const STATS_RIGHT = 470;
  const MOL_RIGHT = 405;     // CO2 rows: moles, then grams at STATS_RIGHT
  const PANEL_TOP = 84;      // below the yellow curve
  const PANEL_BOTTOM = 292;  // the purple bar at the bottom
  // Row pitch, the same on both pages; the last row of the second page
  // must stay above the arrow.
  const STATS_PITCH = 19.5;
  // The page arrow: centered at ARROW_Y, at the right on the first page
  // (next) and at the left on the second (back); ARROW_ZONE wide to click.
  const ARROW_Y = 280;
  const ARROW_ZONE = 50;

  function statsShown() {
    return showStats && !!(status && status.stats);
  }

  function statText(value) {
    return typeof value === 'string' && value ? value : '-';
  }

  // null label: the units line of the CO2 rows; GAP: half a row of space.
  const GAP = 'gap';
  function statsRows(st) {
    const pair = (value) => (Array.isArray(value) ? value : []);
    if (statsPage === 0) {
      return [
        ['Temperature mode', st.tempMode],
        ['Total chilling time', st.chillTime],
        ['Total heating time', st.heatTime],
        [GAP],
        ['Headspace volume (L)', st.headspaceVolume],
        ['Dumped volume (L)', st.dumpedVolume],
        ['Added volume (L)', st.addedVolume],
        ['Dumps', st.dumpCount],
        ['Additions', st.additionCount],
      ];
    }
    return [
      ['Total reliefs', st.reliefCount],
      [null],
      ['CO2 headspace', ...pair(st.co2Headspace)],
      ['CO2 in solution', ...pair(st.co2Solution)],
      ['CO2 vented', ...pair(st.co2Vented)],
      ['CO2 adjustment', ...pair(st.co2Adjust)],
      [GAP],
      ['ABV fermentation (%)', st.abvFermentation],
      ['ABV added (%)', st.abvAdded],
      ['ABV total (%)', st.abvTotal],
    ];
  }

  function drawArrow() {
    const tip = statsPage === 0 ? STATS_RIGHT : STATS_LEFT;
    const base = statsPage === 0 ? tip - 12 : tip + 12;
    ctx.fillStyle = LABEL;
    ctx.beginPath();
    ctx.moveTo(tip, ARROW_Y);
    ctx.lineTo(base, ARROW_Y - 8);
    ctx.lineTo(base, ARROW_Y + 8);
    ctx.closePath();
    ctx.fill();
  }

  function inArrowZone(x, y) {
    if (y < ARROW_Y - 11 || y >= PANEL_BOTTOM) return false;
    return statsPage === 0 ? x >= W - ARROW_ZONE : x >= 218 && x < 218 + ARROW_ZONE;
  }

  function drawStats(st) {
    const rows = statsRows(st);
    for (let i = 0; i < PURPLE_BAR.length; ++i) {
      const x = PURPLE_BAR[i][0];
      const width = (i + 1 < PURPLE_BAR.length ? PURPLE_BAR[i + 1][0] : x + 1) - x;
      fillRect(x, 95, width, 289 - 95, PURPLE_BAR[i][1]);  // above the rounded corner
    }
    fillRect(218, PANEL_TOP, W - 218, 289 - PANEL_TOP, BLACK);
    fillRect(221, 289, W - 221, PANEL_BOTTOM - 289, BLACK);  // keeps the inner curve
    let slot = 0;  // in rows, from the panel top
    rows.forEach(([label, value, grams]) => {
      if (label === GAP) {
        slot += 0.5;
        return;
      }
      const y = Math.round(PANEL_TOP + STATS_PITCH * (slot + 0.5));
      slot += 1;
      if (label === null) {
        // A little higher: the descender of "g" would touch the row below.
        textOut(RIGHT, 12, MOL_RIGHT, y - 4, 'mol', UNIT, '0');
        textOut(RIGHT, 12, STATS_RIGHT, y - 4, 'g', UNIT, '0');
        return;
      }
      textOut(LEFT, 12, STATS_LEFT, y, label, LABEL, '0');
      if (grams === undefined) {
        textOut(RIGHT, 12, STATS_RIGHT, y, statText(value), YELLOW, '0');
      } else {
        textOut(RIGHT, 12, MOL_RIGHT, y, statText(value), YELLOW, '0');
        textOut(RIGHT, 12, STATS_RIGHT, y, statText(grams), YELLOW, '0');
      }
    });
    drawArrow();
  }

  // Touch zones in displayUtils.cpp processTouch(). The TFT graph, keyboard,
  // task and batch screens are the existing web pages here. Paths are
  // relative so the page also works under the cloud's /p/<id>/dashboard/;
  // a read-only status (cloud) keeps only the graphs.
  function mainAction(x, y) {
    // The arrow changes the statistics page; a click anywhere else on the
    // panel goes back to the normal view.
    if (statsShown() && x >= 218 && y >= PANEL_TOP && y < PANEL_BOTTOM) {
      if (inArrowZone(x, y)) return () => setStatsPage(1 - statsPage);
      return () => setStats(false);
    }
    const editable = !(status && status.readOnly);
    if (editable && x >= 45 && x <= 160 && y <= 50) return () => go('../batch');
    if (editable && x < 80) return () => go('../tasks');
    if (x >= 125 && x <= 220 && y >= 88 && y <= 148) return () => go('../graphs/#temperature');
    if (x >= 235 && x <= 470 && y <= 55) return () => go('../graphs/#evolution');
    if (x >= 125 && x <= 220 && y >= 162 && y <= 219) return () => go('../graphs/#attenuation');
    if (x >= 125 && x <= 220 && y >= 235 && y <= 301) return () => go('../graphs/#pressure');
    // The cloud has its own set point page (status.setpointLink).
    const setpoints = (editable || (status && status.setpointLink)) && !statsShown();
    if (setpoints && x >= 260 && x <= 430 && ((y >= 85 && y <= 165) || (y >= 230 && y <= 262)))
      return () => go('../setpoint');
    return null;
  }

  function go(path) {
    window.location.href = path;
  }

  // ------------------------------------------------------------ plumbing
  function drawLoading() {
    fillRect(0, 0, W, H, BLACK);
    glcd('Loading...', '16px Arial, Helvetica, sans-serif', W / 2, H / 2, 'MC', LIGHTGREY);
  }

  function render() {
    if (backgroundSettled && firstPollDone) drawMain();
    else drawLoading();
  }

  // Top line: on the cloud the link back to the list (status.back), on the
  // Povoto the menu icon (/menu); the statistics icon when there are stats.
  // Cloud only: the site name and the data age below the screen.
  function applyPageTexts() {
    const text = status && typeof status.updated === 'string' ? status.updated : '';
    const lineChanged = !text !== updated.hidden;
    ageText.textContent = text;
    siteText.textContent = text && typeof status.site === 'string' ? status.site : '';
    updated.hidden = !text;
    const cloud = !!(status && status.back && typeof status.back.href === 'string');
    if (cloud) {
      back.href = status.back.href;
      back.textContent = `← ${status.back.label}`;
    }
    back.hidden = !cloud;
    menu.hidden = cloud;
    statsButton.hidden = !(status && status.stats);
    statsButton.setAttribute('aria-pressed', String(statsShown()));
    if (lineChanged) resize(); // the line below the screen appeared or vanished
  }

  function setStats(on) {
    showStats = on;
    statsPage = 0;
    statsButton.setAttribute('aria-pressed', String(statsShown()));
    render();
  }

  function setStatsPage(index) {
    statsPage = index;
    render();
  }

  statsButton.addEventListener('click', () => setStats(!showStats));

  // The screen takes what the link, frame and signature leave of the window.
  function resize() {
    const pageBox = page.getBoundingClientRect();
    const canvasBox = canvas.getBoundingClientRect();
    const extraWidth = pageBox.width - canvasBox.width;
    const extraHeight = pageBox.height - canvasBox.height;
    const scale = Math.max(0.1, Math.min((window.innerWidth - extraWidth) / W,
                                         (window.innerHeight - extraHeight) / H, MAX_SCALE));
    const ratio = window.devicePixelRatio || 1;
    canvas.style.width = `${W * scale}px`;
    canvas.style.height = `${H * scale}px`;
    canvas.width = Math.round(W * scale * ratio);
    canvas.height = Math.round(H * scale * ratio);
    ctx.setTransform(canvas.width / W, 0, 0, canvas.height / H, 0, 0);
    ctx.imageSmoothingEnabled = true;
    ctx.imageSmoothingQuality = 'high';
    render();
  }

  function screenPoint(event) {
    const rect = canvas.getBoundingClientRect();
    return [Math.floor(((event.clientX - rect.left) * W) / rect.width),
            Math.floor(((event.clientY - rect.top) * H) / rect.height)];
  }

  canvas.addEventListener('click', (event) => {
    const action = mainAction(...screenPoint(event));
    if (action) action();
  });
  canvas.addEventListener('mousemove', (event) => {
    canvas.style.cursor = mainAction(...screenPoint(event)) ? 'pointer' : 'default';
  });

  let pollTimer = 0;
  async function poll() {
    clearTimeout(pollTimer);
    try {
      const response = await fetch('status.json', { cache: 'no-store' });
      if (!response.ok) throw new Error(response.statusText);
      status = await response.json();
      if (status.povotoNum !== undefined && status.povotoNum !== '') document.title = 'Povoto Dashboard - ' + status.povotoNum;
      applyPageTexts();
      online = true;
    } catch (error) {
      online = false;
    }
    firstPollDone = true;
    render();
    if (!document.hidden) pollTimer = setTimeout(poll, STATUS_MS);
  }

  document.addEventListener('visibilitychange', () => {
    if (!document.hidden) poll();
  });
  window.addEventListener('resize', resize);

  async function start() {
    try {
      const face = new FontFace('Swiss911', 'url(lcars.ttf)');
      document.fonts.add(await face.load());
      gfxFamily = 'Swiss911';
    } catch (error) {
      // Keep the condensed fallback family.
    }
    calibrateGfx();
    resize();
    poll();
  }

  start();
})();
