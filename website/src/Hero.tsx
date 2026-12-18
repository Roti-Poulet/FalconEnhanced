import { useEffect, useRef } from 'react';
import type { RefObject } from 'react';
import { REPO, VERSION, downloads, downloadUrl } from './data';
import { Arrow, GitHub } from './icons';
import { Btn } from './ui';

// The hero's own weather: a few square flakes drifting over the screenshot, and a slow parallax. Both stop for
// prefers-reduced-motion, and the canvas stops drawing while it is off screen.

function Snow() {
  const canvas = useRef<HTMLCanvasElement>(null);

  useEffect(() => {
    const c = canvas.current;
    if (!c) return;
    const ctx = c.getContext('2d');
    if (!ctx) return;

    const reduce = window.matchMedia('(prefers-reduced-motion: reduce)').matches;
    let dpr = Math.min(2, window.devicePixelRatio || 1);
    let w = 0;
    let h = 0;
    let raf = 0;
    let last = 0;
    let onScreen = true;

    type Flake = { x: number; y: number; size: number; fall: number; phase: number; drift: number; alpha: number };
    let flakes: Flake[] = [];

    const paint = (dt: number, time: number) => {
      ctx.clearRect(0, 0, w, h);
      for (const f of flakes) {
        f.y += f.fall * dt;
        f.x += Math.sin(time * 0.00035 + f.phase) * f.drift * dt;
        if (f.y > h + 4) f.y = -4;
        if (f.x < -4) f.x = w + 4;
        if (f.x > w + 4) f.x = -4;
        ctx.globalAlpha = f.alpha;
        ctx.fillStyle = '#ffffff';
        ctx.fillRect(f.x, f.y, f.size, f.size);
      }
      ctx.globalAlpha = 1;
    };

    const build = () => {
      w = c.clientWidth;
      h = c.clientHeight;
      c.width = Math.max(1, Math.round(w * dpr));
      c.height = Math.max(1, Math.round(h * dpr));
      ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
      const count = Math.round(Math.min(64, w / 24));
      flakes = Array.from({ length: count }, () => ({
        x: Math.random() * w,
        y: Math.random() * h,
        size: Math.random() < 0.72 ? 1 : 2,
        fall: 5 + Math.random() * 16,
        phase: Math.random() * Math.PI * 2,
        drift: 5 + Math.random() * 10,
        alpha: 0.14 + Math.random() * 0.34,
      }));
      if (reduce) paint(0, 0);
    };

    const loop = (t: number) => {
      const dt = last ? Math.min(0.05, (t - last) / 1000) : 0.016;
      last = t;
      paint(dt, t);
      raf = requestAnimationFrame(loop);
    };

    const start = () => {
      if (reduce || raf) return;
      last = 0;
      raf = requestAnimationFrame(loop);
    };
    const stop = () => {
      cancelAnimationFrame(raf);
      raf = 0;
    };

    build();
    window.addEventListener('resize', build);
    const onVisibility = () => (document.hidden || !onScreen ? stop() : start());
    document.addEventListener('visibilitychange', onVisibility);

    const io = new IntersectionObserver(([entry]) => {
      onScreen = entry.isIntersecting;
      onVisibility();
    });
    io.observe(c);
    start();

    return () => {
      stop();
      io.disconnect();
      window.removeEventListener('resize', build);
      document.removeEventListener('visibilitychange', onVisibility);
    };
  }, []);

  return <canvas ref={canvas} className="hero-snow" aria-hidden="true" />;
}

/** Moves the scene a little as the pointer moves. Writes --mx / --my (-1..1) on the element; CSS does the rest. */
function useParallax(ref: RefObject<HTMLElement | null>) {
  useEffect(() => {
    const el = ref.current;
    if (!el) return;
    if (window.matchMedia('(prefers-reduced-motion: reduce)').matches || window.matchMedia('(hover: none)').matches) return;

    let targetX = 0;
    let targetY = 0;
    let x = 0;
    let y = 0;
    let raf = 0;

    const step = () => {
      x += (targetX - x) * 0.06;
      y += (targetY - y) * 0.06;
      el.style.setProperty('--mx', x.toFixed(4));
      el.style.setProperty('--my', y.toFixed(4));
      if (Math.abs(targetX - x) > 0.001 || Math.abs(targetY - y) > 0.001) raf = requestAnimationFrame(step);
      else raf = 0;
    };

    const onMove = (e: PointerEvent) => {
      targetX = (e.clientX / window.innerWidth) * 2 - 1;
      targetY = (e.clientY / window.innerHeight) * 2 - 1;
      if (!raf) raf = requestAnimationFrame(step);
    };

    window.addEventListener('pointermove', onMove, { passive: true });
    return () => {
      window.removeEventListener('pointermove', onMove);
      cancelAnimationFrame(raf);
    };
  }, [ref]);
}

export function Hero() {
  const ref = useRef<HTMLElement>(null);
  useParallax(ref);
  const win = downloads.find((d) => d.id === 'windows')!;

  return (
    <section className="hero" id="top" ref={ref}>
      <div className="hero-bg" aria-hidden="true">
        <img className="hero-art" src="/valley.jpg" alt="" draggable={false} />
        <span className="hero-scrim" />
        <span className="hero-floor" />
        <Snow />
      </div>

      <div className="container hero-inner">
        <div className="hero-head">
          <p className="kicker">
            <span className="kicker-mark" />
            Minecraft: Java Edition 26.4
          </p>
          <a className="release-chip" href="#releases">
            <span className="dot" />
            v{VERSION} is out
            <span className="chip-sep">·</span>
            <span className="chip-quiet">shader packs in progress</span>
            <Arrow />
          </a>
        </div>

        <h1 className="hero-title" data-reveal>
          The game you know.
          <br />
          Rebuilt in C++<span className="title-dot">.</span>
        </h1>

        <div className="hero-body">
          <div className="hero-copy" data-reveal>
            <p className="hero-lead">
              A native Minecraft: Java Edition client and its own launcher. No Java, the game’s own menus, and a world ready in seconds. It reads the copy of the game you
              own — and it is open source.
            </p>
            <div className="hero-actions">
              <Btn href={downloadUrl(win.file)} variant="primary" size="lg" download>
                Download for Windows
              </Btn>
              <Btn href="#download" variant="ghost" size="lg">
                Linux &amp; macOS
              </Btn>
            </div>
            <div className="hero-meta">
              <span>v{VERSION}</span>
              <span className="meta-line" />
              <span>{win.size}</span>
              <span className="meta-line" />
              <a className="meta-link" href={REPO} target="_blank" rel="noreferrer">
                <GitHub />
                Source
              </a>
            </div>
            <p className="hero-fine">Needs a Microsoft account that owns Java Edition. Windows, Linux and macOS.</p>
          </div>

          <div className="hero-media">
            <figure className="hero-frame" aria-label="A Falcon singleplayer world">
              <div className="frame-bar">
                <span className="frame-name">falcon.exe</span>
                <span className="frame-meta">singleplayer · 26.4</span>
              </div>
              <img src="/world.jpg" alt="A snowy hill above a lake, rendered by Falcon" width="1280" height="720" draggable={false} />
            </figure>
            <figure className="hero-frame hero-frame-sm" aria-hidden="true">
              <img src="/chasm.jpg" alt="" width="1920" height="803" draggable={false} />
            </figure>
            <p className="hero-credit">Rendered by Falcon · render distance 14</p>
          </div>
        </div>
      </div>

      <div className="container hero-foot">
        <span className="hero-foot-line" />
        <span className="hero-foot-text">Independent project, not affiliated with Mojang or Microsoft</span>
        <a className="scroll-hint" href="#client">
          Scroll
          <span />
        </a>
      </div>
    </section>
  );
}
