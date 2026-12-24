#pragma once

// The share page itself: one self-contained HTML file (no network, no libraries).
// It reads `window.SONGBOARD_MIX` from mix.js beside it (SharePage.h writes both) and
// plays the audio file named there. {{TITLE}}, {{DESCRIPTION}} and {{TRACKS}} are filled
// in by stemdeck::share::page(), already escaped, so the page says what it is to a
// reader with scripts off and to a link preview.
//
// Kept as pieces: a compiler may refuse one string literal over about 16 KB.
// Every name that reaches the page is put there with textContent, never as markup.
//
// To look at it: StemDeckSharePage --sample <folder> writes a sample folder to open.

namespace stemdeck::share
{
inline constexpr const char* const kPagePieces[] = {
R"SBPAGE(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1, viewport-fit=cover">
<title>{{TITLE}}</title>
<meta name="description" content="{{DESCRIPTION}}">
<meta property="og:type" content="music.playlist">
<meta property="og:title" content="{{TITLE}}">
<meta property="og:description" content="{{DESCRIPTION}}">
<meta name="twitter:card" content="summary">
<meta name="theme-color" content="#111111">
<meta name="color-scheme" content="light dark">
<link rel="icon" href="data:,">
<script>
/* Day or night before the first paint: the reader's choice if they made one here, else the system's. */
(function () {
  var t = null;
  try { t = window.localStorage.getItem("songboard-theme"); } catch (x) {}
  if (t !== "night" && t !== "day") t = window.matchMedia && window.matchMedia("(prefers-color-scheme: dark)").matches ? "night" : "day";
  document.documentElement.setAttribute("data-theme", t);
})();
</script>
<style>
:root {
  --bg-app: #FFFFFF; --bg-panel: #F5F6F7; --bg-well: #ECEDEF; --border-faint: #DFE1E4; --border-subtle: #C9CCD1;
  --fg-primary: #111111; --fg-secondary: #2E3135; --fg-muted: #55595E; --fg-faint: #8A8F95;
  --block-vox: #FF8DB0; --block-drm: #7DB8FF; --block-bas: #5FE0CC; --block-oth: #C9C7BC; --block-whole: #B9BDC3;
  --block-off: #ECEDEF; --bar-face: #111111; --bar-control: #33363A; --bar-text: #FFFFFF; --bar-text-dim: #C4C8CD;
  --bar-warn: #FF7A8A; --radius-control: 8px; --radius-inner: 4px;
  --label: 92px; --bar-height: 76px;
  --now-face: #111111; --now-text: #FFFFFF; --now-dim: #C4C8CD; --wave: #B9BDC3; --wave-played: #111111; --focus: #1A5FBD;
  color-scheme: light;
}
/* Night: the same page on a dark ground. The stem colours do not change: they mean the stem. */
:root[data-theme="night"] {
  --bg-app: #101214; --bg-panel: #181B1E; --bg-well: #262A2E; --border-faint: #2A2E33; --border-subtle: #3A3F45;
  --fg-primary: #F2F3F4; --fg-secondary: #D5D8DC; --fg-muted: #A4A9B0; --fg-faint: #6F757C;
  --block-whole: #7E848B; --block-off: #1E2226; --bar-face: #1C1F23; --bar-control: #33373C;
  --now-face: #F2F3F4; --now-text: #111111; --now-dim: #4A4E53; --wave: #4A5058; --wave-played: #F2F3F4; --focus: #7DB8FF;
  color-scheme: dark;
}
* { box-sizing: border-box; }
html { -webkit-text-size-adjust: 100%; }
body {
  margin: 0; background: var(--bg-app); color: var(--fg-primary);
  font-family: -apple-system, "Inter", system-ui, "Segoe UI", Roboto, sans-serif;
  font-feature-settings: "tnum" 1; font-size: 15px; line-height: 1.4;
  padding-bottom: calc(var(--bar-height) + env(safe-area-inset-bottom, 0px) + 24px);
}
main { max-width: 1120px; margin: 0 auto; padding: 0 24px; }
h1, h2 { font-weight: 800; letter-spacing: -0.01em; margin: 0; }
.top { padding: 40px 0 28px; position: relative; }
.theme {
  position: absolute; top: 32px; right: 0; height: 44px; min-width: 76px; padding: 0 14px; border: 0; border-radius: var(--radius-control);
  background: var(--bg-well); color: var(--fg-primary); font: inherit; font-weight: 700; font-size: 14px; cursor: pointer;
}
.top h1, .top .eyebrow { margin-right: 92px; }
.eyebrow { margin: 0 0 8px; color: var(--fg-muted); font-size: 13px; }
h1 { font-size: clamp(28px, 5vw, 46px); line-height: 1.05; overflow-wrap: anywhere; }
.facts { margin: 12px 0 0; color: var(--fg-secondary); font-size: 15px; }
h2 { font-size: 18px; margin: 0 0 12px; }
section { margin: 0 0 36px; }

/* The timeline: the mix's level on top, then one row for each stem of each channel. */
.timeline { position: relative; user-select: none; -webkit-user-select: none; touch-action: pan-y; cursor: pointer; }
.lane { display: flex; align-items: stretch; margin: 0 0 4px; }
.lane .name {
  flex: 0 0 var(--label); padding-right: 10px; color: var(--fg-muted); font-size: 12px;
  display: flex; align-items: center; white-space: nowrap; overflow: hidden; text-overflow: ellipsis;
}
.lane .track { position: relative; flex: 1 1 auto; min-width: 0; height: 22px; background: var(--block-off); border-radius: var(--radius-inner); overflow: hidden; }
.lane.wave .track { height: 72px; background: var(--bg-panel); }
.lane.marks .track { height: 22px; background: none; overflow: visible; }
.wave canvas { position: absolute; inset: 0; width: 100%; height: 100%; display: block; }
.wave .played { clip-path: inset(0 100% 0 0); }
.block { position: absolute; top: 0; bottom: 0; min-width: 2px; }
.s0 { background: var(--block-vox); } .s1 { background: var(--block-drm); }
.s2 { background: var(--block-bas); } .s3 { background: var(--block-oth); } .sx { background: var(--block-whole); }
.mark {
  position: absolute; top: 0; height: 22px; min-width: 20px; padding: 0 6px; margin: 0; border: 0;
  font: inherit; font-size: 11px; font-weight: 600; line-height: 22px; color: var(--fg-primary);
  background: var(--bg-well); border-radius: var(--radius-inner); cursor: pointer; white-space: nowrap;
}
.mark.now { background: var(--now-face); color: var(--now-text); }
.playhead { position: absolute; top: 0; bottom: 0; left: var(--label); right: 0; pointer-events: none; }
.playhead i { position: absolute; top: 22px; bottom: 0; width: 2px; margin-left: -1px; background: var(--fg-primary); left: 0; }
.legend { display: flex; flex-wrap: wrap; gap: 6px 16px; margin: 12px 0 0 var(--label); padding: 0; list-style: none; color: var(--fg-muted); font-size: 12px; }
.legend li { display: flex; align-items: center; gap: 6px; }
.legend b { width: 12px; height: 12px; border-radius: 3px; display: inline-block; }

/* Tracks */
ol.tracks { list-style: none; margin: 0; padding: 0; border-top: 1px solid var(--border-faint); }
ol.tracks li { border-bottom: 1px solid var(--border-faint); }
ol.tracks li > button, ol.tracks li > .static {
  display: grid; grid-template-columns: 28px 64px 1fr; gap: 8px; align-items: baseline; width: 100%;
  padding: 12px 8px; margin: 0; border: 0; background: none; font: inherit; color: inherit; text-align: left;
}
ol.tracks li > button { cursor: pointer; }
ol.tracks li > button:hover { background: var(--bg-panel); }
ol.tracks .n, ol.tracks .t { color: var(--fg-muted); font-size: 13px; }
ol.tracks .who { overflow-wrap: anywhere; }
ol.tracks .artist { color: var(--fg-muted); }
ol.tracks li.now > button { background: var(--now-face); color: var(--now-text); border-radius: var(--radius-control); }
ol.tracks li.now .n, ol.tracks li.now .t, ol.tracks li.now .artist { color: var(--now-dim); }
.also, .small { color: var(--fg-muted); font-size: 13px; margin: 12px 0 0; }
.small a { color: inherit; }

/* The player: the one dark surface, at the bottom edge. */
.bar {
  position: fixed; left: 0; right: 0; bottom: 0; background: var(--bar-face); color: var(--bar-text); border-top: 1px solid var(--border-faint);
  padding: 10px 16px calc(10px + env(safe-area-inset-bottom, 0px));
}
.bar .in { max-width: 1120px; margin: 0 auto; display: grid; grid-template-columns: auto minmax(0, 1fr) auto; gap: 6px 14px; align-items: center; }
.keys { display: flex; gap: 6px; }
.bar button {
  height: 44px; min-width: 44px; padding: 0 14px; border: 0; border-radius: var(--radius-control);
  background: var(--bar-control); color: var(--bar-text); font: inherit; font-weight: 700; font-size: 14px; cursor: pointer;
}
.bar button.play { background: #FFFFFF; color: #111111; min-width: 92px; }
.bar button:disabled { opacity: 0.45; cursor: default; }
.now-line { min-width: 0; }
.now-line .what { white-space: nowrap; overflow: hidden; text-overflow: ellipsis; font-weight: 700; font-size: 14px; }
.now-line .what.warn { color: var(--bar-warn); white-space: normal; }
.now-line .when { color: var(--bar-text-dim); font-size: 12px; }
.seek { grid-column: 1 / -1; width: 100%; margin: 0; height: 20px; accent-color: #FFFFFF; cursor: pointer; }
:focus-visible { outline: 2px solid var(--focus); outline-offset: 2px; }
.bar :focus-visible { outline-color: #7DB8FF; }

@media (max-width: 640px) {
  :root { --label: 62px; --bar-height: 124px; }
  main { padding: 0 14px; }
  .top { padding: 24px 0 20px; }
  .theme { top: 16px; }
  .lane .track { height: 16px; } .lane.wave .track { height: 56px; }
  .lane .name { font-size: 11px; padding-right: 6px; }
  .bar .in { grid-template-columns: minmax(0, 1fr) auto; }
  .now-line { grid-column: 1 / -1; grid-row: 1; }
  .keys { grid-row: 2; } .bar .copy { grid-row: 2; }
  ol.tracks li > button, ol.tracks li > .static { grid-template-columns: 22px 54px 1fr; padding: 12px 4px; }
}
@media print { .bar, .theme { display: none; } body { padding-bottom: 0; } }
</style>
</head>
)SBPAGE",
R"SBPAGE(<body>
<main>
  <header class="top">
    <button type="button" class="theme" id="theme" aria-pressed="false" title="Switch between a light and a dark page">Night</button>
    <p class="eyebrow">A mix made with Songboard</p>
    <h1 id="title">{{TITLE}}</h1>
    <p class="facts" id="facts">{{DESCRIPTION}}</p>
  </header>

  <section aria-labelledby="h-timeline" id="timeline-section" hidden>
    <h2 id="h-timeline">The mix</h2>
    <div class="timeline" id="timeline">
      <div class="lane marks"><div class="name"></div><div class="track" id="marks"></div></div>
      <div class="lane wave"><div class="name">Level</div>
        <div class="track"><canvas id="wave" aria-hidden="true"></canvas><canvas id="wave-played" class="played" aria-hidden="true"></canvas></div>
      </div>
      <div id="lanes"></div>
      <div class="playhead" aria-hidden="true"><i id="playhead"></i></div>
    </div>
    <ul class="legend" id="legend" aria-label="What the colours mean"></ul>
  </section>

  <section aria-labelledby="h-tracks">
    <h2 id="h-tracks">Tracks</h2>
    <ol class="tracks" id="tracks">
{{TRACKS}}
    </ol>
    <p class="also" id="also" hidden></p>
  </section>

  <p class="small" id="made"></p>
  <noscript><p class="small">Turn on scripts to play this mix here. The tracks and their times are listed above.</p></noscript>
</main>

<div class="bar" role="region" aria-label="Player">
  <div class="in">
    <div class="keys">
      <button type="button" class="play" id="play" disabled>Play</button>
      <button type="button" id="prev" aria-label="Previous track" title="Previous track" disabled>&#9664;&#9664;</button>
      <button type="button" id="next" aria-label="Next track" title="Next track" disabled>&#9654;&#9654;</button>
    </div>
    <div class="now-line">
      <div class="what" id="what" aria-live="polite">Loading the mix</div>
      <div class="when" id="when">&nbsp;</div>
    </div>
    <button type="button" class="copy" id="copy" title="Copy a link that starts at this moment" disabled>Copy link</button>
    <input class="seek" id="seek" type="range" min="0" max="1" step="1" value="0" aria-label="Place in the mix" disabled>
  </div>
</div>
<audio id="audio" preload="metadata"></audio>
<script src="mix.js"></script>
)SBPAGE",
R"SBPAGE(<script>
(function () {
  "use strict";
  var M = window.SONGBOARD_MIX;
  var $ = function (id) { return document.getElementById(id); };
  var audio = $("audio"), what = $("what"), when = $("when"), seek = $("seek");

  function clock(seconds) {
    var t = Math.max(0, Math.round(seconds)), h = Math.floor(t / 3600), m = Math.floor(t / 60) % 60, s = t % 60;
    var two = function (v) { return (v < 10 ? "0" : "") + v; };
    return h > 0 ? h + ":" + two(m) + ":" + two(s) : two(m) + ":" + two(s);
  }
  function spoken(seconds) {
    var t = Math.max(0, Math.round(seconds)), h = Math.floor(t / 3600), m = Math.floor(t / 60) % 60, s = t % 60;
    return (h ? h + " h " : "") + (m ? m + " min " : "") + s + " s";
  }
  function el(tag, cls, text) {
    var e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text !== undefined) e.textContent = text;
    return e;
  }
  function warn(text) { what.textContent = text; what.className = "what warn"; when.textContent = "\u00a0"; }

  // ── Day and night ──────────────────────────────────────────────────────────
  var themeKey = $("theme"), root = document.documentElement, redraw = function () {};
  function showTheme() {
    var night = root.getAttribute("data-theme") === "night";
    themeKey.textContent = night ? "Day" : "Night";
    themeKey.setAttribute("aria-pressed", night ? "true" : "false");
    themeKey.setAttribute("aria-label", night ? "Night page, on. Switch to the light page" : "Night page, off. Switch to the dark page");
    var meta = document.querySelector('meta[name="theme-color"]');
    if (meta) meta.setAttribute("content", night ? "#1C1F23" : "#111111");
    redraw();
  }
  themeKey.addEventListener("click", function () {
    var next = root.getAttribute("data-theme") === "night" ? "day" : "night";
    root.setAttribute("data-theme", next);
    try { window.localStorage.setItem("songboard-theme", next); } catch (x) {}
    showTheme();
  });
  // The system changing its own setting is followed until the reader chooses here.
  if (window.matchMedia) {
    var system = window.matchMedia("(prefers-color-scheme: dark)"), follow = function (e) {
      var chosen = null;
      try { chosen = window.localStorage.getItem("songboard-theme"); } catch (x) {}
      if (chosen === "night" || chosen === "day") return;
      root.setAttribute("data-theme", e.matches ? "night" : "day"); showTheme();
    };
    if (system.addEventListener) system.addEventListener("change", follow); else if (system.addListener) system.addListener(follow);
  }
  showTheme();

  if (!M || !M.audio || !(M.seconds > 0)) {
    warn("The mix's details (mix.js) are missing. Keep every file of this folder together.");
    return;
  }

  var total = M.seconds, tracks = M.tracks || [], rows = M.rows || [], peaks = M.peaks || [];
  var nameOf = function (t) { return t.artist ? t.artist + " - " + t.title : t.title; };
  var pct = function (seconds) { return Math.min(100, Math.max(0, seconds / total * 100)); };

  // ── Words ──────────────────────────────────────────────────────────────────
  document.title = M.title;
  $("title").textContent = M.title;
  var facts = [clock(total)];
  if (tracks.length) facts.push(tracks.length + (tracks.length === 1 ? " track" : " tracks"));
  if (M.bpm > 0) facts.push((M.tempoMoved ? "starts at " : "") + (Math.round(M.bpm * 10) / 10) + " BPM");
  $("facts").textContent = facts.join("  \u00b7  ");
  if (M.also && M.also.length) { $("also").hidden = false; $("also").textContent = "Also in the mix: " + M.also.join("; "); }
  $("made").textContent = M.made ? "Exported " + M.made + "." : "";

  // ── Tracks ─────────────────────────────────────────────────────────────────
  var list = $("tracks"), items = [], marks = [];
  list.textContent = "";
  tracks.forEach(function (t, i) {
    var li = el("li"), b = el("button");
    b.type = "button";
    b.appendChild(el("span", "n", String(i + 1)));
    b.appendChild(el("span", "t", clock(t.t)));
    var who = el("span", "who");
    who.appendChild(el("span", "title", t.title));
    if (t.artist) { who.appendChild(document.createTextNode(" ")); who.appendChild(el("span", "artist", t.artist)); }
    b.appendChild(who);
    b.setAttribute("aria-label", "Play from track " + (i + 1) + ", " + nameOf(t) + ", at " + spoken(t.t));
    b.addEventListener("click", function () { go(t.t, true); });
    li.appendChild(b); list.appendChild(li); items.push(li);
  });
  if (!tracks.length) list.appendChild(el("li", "", "")).appendChild(el("div", "static", "No named tracks in this mix."));

  // ── Timeline ───────────────────────────────────────────────────────────────
  var stemNames = ["Vocals", "Drums", "Bass", "Other"], used = {};
  var lanes = $("lanes");
  rows.forEach(function (row) {
    var lane = el("div", "lane"), track = el("div", "track");
    var label = row.name + (row.channel ? " " + row.channel : "");
    var name = el("div", "name", label);
    name.title = label;
    var cls = row.stem >= 0 && row.stem <= 3 ? "s" + row.stem : "sx";
    used[cls] = true;
    (row.blocks || []).forEach(function (b) {
      var start = b[0], end = b[1], fadeIn = b[2] || 0, fadeOut = b[3] || 0, len = Math.max(1e-6, end - start);
      var d = el("div", "block " + cls);
      d.style.left = pct(start) + "%";
      d.style.width = Math.max(0, pct(end) - pct(start)) + "%";
      // A fade is a slant, as in the app.
      if (fadeIn > 0 || fadeOut > 0) {
        var a = Math.min(100, fadeIn / len * 100), z = Math.max(0, 100 - fadeOut / len * 100);
        d.style.clipPath = "polygon(0 100%, " + a + "% 0, " + z + "% 0, 100% 100%)";
      }
      var song = M.names && b[4] >= 0 ? M.names[b[4]] : "";
      d.title = (song ? song + ": " : "") + label + ", " + clock(start) + " to " + clock(end);
      track.appendChild(d);
    });
    lane.appendChild(name); lane.appendChild(track); lanes.appendChild(lane);
  });
  var legend = $("legend");
  [["s0", 0], ["s1", 1], ["s2", 2], ["s3", 3], ["sx", -1]].forEach(function (k) {
    if (!used[k[0]]) return;
    var li = el("li"); li.appendChild(el("b", k[0])); li.appendChild(document.createTextNode(k[1] < 0 ? "Whole channel" : stemNames[k[1]]));
    legend.appendChild(li);
  });
  var markLane = $("marks");
  tracks.forEach(function (t, i) {
    var m = el("button", "mark", String(i + 1));
    m.type = "button"; m.tabIndex = -1; m.setAttribute("aria-hidden", "true");
    m.title = clock(t.t) + "  " + nameOf(t);
    m.style.left = pct(t.t) + "%";
    m.addEventListener("click", function (e) { e.stopPropagation(); go(t.t, true); });
    markLane.appendChild(m); marks.push(m);
  });
  $("timeline-section").hidden = !(peaks.length || rows.length);

  function drawWave() {
    var css = window.getComputedStyle(document.documentElement);
    ["wave", "wave-played"].forEach(function (id, played) {
      var c = $(id), w = c.clientWidth, h = c.clientHeight, r = window.devicePixelRatio || 1;
      if (!w || !h) return;
      c.width = Math.round(w * r); c.height = Math.round(h * r);
      var g = c.getContext("2d");
      g.scale(r, r); g.clearRect(0, 0, w, h);
      g.fillStyle = (css.getPropertyValue(played ? "--wave-played" : "--wave") || (played ? "#111111" : "#B9BDC3")).trim();
      if (!peaks.length) return;
      var bars = Math.max(1, Math.floor(w / 3)), mid = h / 2;
      for (var i = 0; i < bars; i++) {
        var from = Math.floor(i * peaks.length / bars), to = Math.max(from + 1, Math.floor((i + 1) * peaks.length / bars)), top = 0;
        for (var k = from; k < to && k < peaks.length; k++) top = Math.max(top, peaks[k]);
        var half = Math.max(0.5, top / 255 * (mid - 2));
        g.fillRect(i * w / bars, mid - half, Math.max(1, w / bars - 1), half * 2);
      }
    });
  }
  redraw = drawWave;
  drawWave();
  if (window.ResizeObserver) new ResizeObserver(drawWave).observe($("wave"));
  else window.addEventListener("resize", drawWave);
)SBPAGE",
R"SBPAGE(
  // ── Playing ────────────────────────────────────────────────────────────────
  var ready = false, wanted = -1, current = -2, dragging = false;
  seek.max = Math.ceil(total);

  function trackAt(seconds) {
    var at = -1;
    for (var i = 0; i < tracks.length; i++) if (tracks[i].t <= seconds + 0.05) at = i;
    return at;
  }
  function show(seconds) {
    var p = pct(seconds);
    $("playhead").style.left = p + "%";
    $("wave-played").style.clipPath = "inset(0 " + (100 - p) + "% 0 0)";
    if (!dragging) seek.value = Math.round(seconds);
    seek.setAttribute("aria-valuetext", spoken(seconds) + " of " + spoken(total));
    when.textContent = clock(seconds) + " / " + clock(total);
    var at = trackAt(seconds);
    if (at === current) return;
    current = at;
    items.forEach(function (li, i) { li.className = i === at ? "now" : ""; if (i === at) li.setAttribute("aria-current", "true"); else li.removeAttribute("aria-current"); });
    marks.forEach(function (m, i) { m.className = i === at ? "mark now" : "mark"; });
    what.className = "what";
    what.textContent = at >= 0 ? (at + 1) + ". " + nameOf(tracks[at]) : M.title;
    if ("mediaSession" in navigator && window.MediaMetadata) {
      navigator.mediaSession.metadata = new MediaMetadata({
        title: at >= 0 ? tracks[at].title : M.title, artist: at >= 0 ? (tracks[at].artist || "") : "", album: M.title });
    }
  }
  function now() { return wanted >= 0 ? wanted : (audio.currentTime || 0); }
  function go(seconds, andPlay) {
    seconds = Math.min(Math.max(0, seconds), Math.max(0, total - 0.25));
    if (ready) { audio.currentTime = seconds; wanted = -1; } else wanted = seconds;
    show(seconds);
    if (andPlay) play();
  }
  function play() {
    var p = audio.play();
    if (p && p.catch) p.catch(function () { /* the browser wants a press first: the Play button is that */ });
  }
  function step(by) {
    var at = trackAt(now());
    if (by < 0) go(at > 0 && now() - tracks[at].t < 3 ? tracks[at - 1].t : (at >= 0 ? tracks[at].t : 0), !audio.paused);
    else if (at + 1 < tracks.length) go(tracks[at + 1].t, !audio.paused);
  }

  audio.addEventListener("loadedmetadata", function () {
    ready = true;
    if (isFinite(audio.duration) && audio.duration > 0 && Math.abs(audio.duration - total) > 1) { total = audio.duration; seek.max = Math.ceil(total); }
    if (wanted >= 0) { audio.currentTime = Math.min(wanted, total - 0.25); wanted = -1; }
    show(now());
  });
  audio.addEventListener("timeupdate", function () { if (!dragging) show(now()); });
  audio.addEventListener("play", function () { $("play").textContent = "Pause"; tick(); });
  audio.addEventListener("pause", function () { $("play").textContent = "Play"; });
  audio.addEventListener("ended", function () { $("play").textContent = "Play"; });
  audio.addEventListener("error", function () {
    $("play").disabled = true;
    warn("The audio (" + M.audio + ") could not be played. Keep every file of this folder together.");
  });
  function tick() { if (audio.paused) return; if (!dragging) show(now()); window.requestAnimationFrame(tick); }

  $("play").addEventListener("click", function () { if (audio.paused) play(); else audio.pause(); });
  $("prev").addEventListener("click", function () { step(-1); });
  $("next").addEventListener("click", function () { step(1); });
  seek.addEventListener("input", function () { dragging = true; show(Number(seek.value)); });
  seek.addEventListener("change", function () { dragging = false; go(Number(seek.value), false); });

  // Press or drag anywhere on the timeline.
  var timeline = $("timeline"), down = false;
  function placeOf(e) {
    var box = $("wave").getBoundingClientRect();
    return Math.min(1, Math.max(0, (e.clientX - box.left) / Math.max(1, box.width))) * total;
  }
  timeline.addEventListener("pointerdown", function (e) {
    if (e.button !== undefined && e.button !== 0) return;
    down = true; dragging = true;
    if (timeline.setPointerCapture) { try { timeline.setPointerCapture(e.pointerId); } catch (x) {} }
    show(placeOf(e));
  });
  timeline.addEventListener("pointermove", function (e) { if (down) show(placeOf(e)); });
  timeline.addEventListener("pointerup", function (e) { if (!down) return; down = false; dragging = false; go(placeOf(e), false); });
  timeline.addEventListener("pointercancel", function () { down = false; dragging = false; show(now()); });

  document.addEventListener("keydown", function (e) {
    var t = e.target, tag = t && t.tagName;
    if (e.metaKey || e.ctrlKey || e.altKey || tag === "INPUT" || tag === "BUTTON" || tag === "A") return;
    if (e.key === " ") { e.preventDefault(); if (audio.paused) play(); else audio.pause(); }
    else if (e.key === "ArrowLeft") { e.preventDefault(); go(now() - 10, false); }
    else if (e.key === "ArrowRight") { e.preventDefault(); go(now() + 10, false); }
  });

  if ("mediaSession" in navigator) {
    var act = function (name, f) { try { navigator.mediaSession.setActionHandler(name, f); } catch (x) {} };
    act("play", play);
    act("pause", function () { audio.pause(); });
    act("previoustrack", function () { step(-1); });
    act("nexttrack", function () { step(1); });
    act("seekto", function (d) { if (d && isFinite(d.seekTime)) go(d.seekTime, false); });
  }

  // A link to this moment: page.html#t=754 (seconds), or #t=12:34.
  function fromHash() {
    var m = /[#&]t=([0-9:.]+)/.exec(window.location.hash || "");
    if (!m) return -1;
    var parts = m[1].split(":"), s = 0;
    for (var i = 0; i < parts.length; i++) s = s * 60 + (parseFloat(parts[i]) || 0);
    return s;
  }
  var copy = $("copy"), copyWords = copy.textContent;
  copy.addEventListener("click", function () {
    var link = window.location.href.split("#")[0] + "#t=" + Math.floor(now());
    var said = function (text) { copy.textContent = text; window.setTimeout(function () { copy.textContent = copyWords; }, 1600); };
    if (navigator.clipboard && navigator.clipboard.writeText)
      navigator.clipboard.writeText(link).then(function () { said("Copied"); }, function () { window.prompt("Copy this link", link); });
    else window.prompt("Copy this link", link);
  });
  window.addEventListener("hashchange", function () { var s = fromHash(); if (s >= 0) go(s, false); });

  ["play", "prev", "next", "copy", "seek"].forEach(function (id) { $(id).disabled = false; });
  if (tracks.length < 2) { $("prev").hidden = true; $("next").hidden = true; }
  audio.src = M.audio;
  var start = fromHash();
  show(0);
  if (start > 0) go(start, false);
})();
</script>
</body>
</html>
)SBPAGE" };
} // namespace stemdeck::share
