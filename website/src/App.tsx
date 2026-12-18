import { useLayoutEffect } from 'react';
import {
  LICENSE,
  REPO,
  VERSION,
  downloadUrl,
  downloads,
  memory,
  memoryRatio,
  startup,
} from './data';
import { Download, GitHub } from './icons';
import { Hero } from './Hero';
import { Client } from './sections/Client';
import { DownloadBand } from './sections/Download';
import { Features } from './sections/Features';
import { Faq, Start, Status } from './sections/Info';
import { Performance } from './sections/Performance';
import { Releases } from './sections/Releases';
import { Screens } from './sections/Screens';

const win = downloads[0];

function Nav() {
  return (
    <header className="nav">
      <div className="container nav-inner">
        <a className="brand" href="#top" aria-label="Falcon, back to the top">
          <img src="/falcon.png" alt="" width="26" height="26" />
          <span className="brand-name">Falcon</span>
          <span className="brand-version mono">v{VERSION}</span>
        </a>

        <nav className="nav-links" aria-label="Sections">
          <a href="#client">Client</a>
          <a href="#features">Features</a>
          <a href="#screens">Screenshots</a>
          <a href="#performance">Performance</a>
          <a href="#releases">Releases</a>
          <a href="#faq">FAQ</a>
        </nav>

        <div className="nav-actions">
          <a className="nav-gh" href={REPO} target="_blank" rel="noreferrer" aria-label="Falcon on GitHub">
            <GitHub />
            <span>GitHub</span>
          </a>
          <a className="nav-dl" href={downloadUrl(win.file)} download>
            <Download />
            <span>Download</span>
          </a>
        </div>
      </div>
    </header>
  );
}

function Tape() {
  const cells = [
    { value: startup.falconFirst.seconds.toFixed(1), unit: 's', text: 'from launch to standing in a new world' },
    { value: String(memory.falcon.mb), unit: 'MB', text: 'working set once the world is ready' },
    { value: memoryRatio.toFixed(1), unit: '×', text: 'less memory than the Java client, same test' },
    { value: '0', unit: 'JVM', text: 'no Java runtime, no garbage collector' },
  ];
  return (
    <section className="tape" aria-label="Measured performance">
      <div className="container tape-inner">
        {cells.map((c) => (
          <div className="tape-cell" key={c.text}>
            <span className="tape-value mono">
              {c.value}
              <em>{c.unit}</em>
            </span>
            <span className="tape-text">{c.text}</span>
          </div>
        ))}
      </div>
      <p className="container tape-source">Same world, same seed, render distance 8, one PC. The method and its limits are under Performance.</p>
    </section>
  );
}

function Footer() {
  return (
    <footer className="footer">
      <div className="container footer-grid">
        <div className="footer-brand">
          <a className="brand" href="#top">
            <img src="/falcon.png" alt="" width="26" height="26" />
            <span className="brand-name">Falcon</span>
          </a>
          <p>A Minecraft: Java Edition 26.4 client, rebuilt in C++ and open source.</p>
          <p className="footer-meta mono">
            v{VERSION} · {LICENSE}
          </p>
        </div>

        <div className="footer-col">
          <h3>Project</h3>
          <a href={REPO} target="_blank" rel="noreferrer">
            Source
          </a>
          <a href={`${REPO}/releases`} target="_blank" rel="noreferrer">
            Releases
          </a>
          <a href={`${REPO}/blob/main/README.md`} target="_blank" rel="noreferrer">
            README
          </a>
          <a href={`${REPO}/blob/main/LICENSE`} target="_blank" rel="noreferrer">
            Licence
          </a>
        </div>

        <div className="footer-col">
          <h3>Documentation</h3>
          <a href={`${REPO}/blob/main/docs/performance.md`} target="_blank" rel="noreferrer">
            Performance
          </a>
          <a href={`${REPO}/blob/main/docs/vs-vanilla.md`} target="_blank" rel="noreferrer">
            Against vanilla
          </a>
          <a href={`${REPO}/blob/main/docs/RENDERING.md`} target="_blank" rel="noreferrer">
            Rendering
          </a>
          <a href={`${REPO}/blob/main/docs/GAMEPLAY.md`} target="_blank" rel="noreferrer">
            Gameplay
          </a>
        </div>

        <div className="footer-col">
          <h3>Legal</h3>
          <span>Independent project, not approved by Mojang or Microsoft.</span>
          <span>Minecraft is a trademark of Mojang Synergies AB.</span>
          <span>Contains no Minecraft assets, code or data.</span>
        </div>
      </div>

      <div className="container footer-bottom">
        <span>Measurements on this page were made on one Windows PC; the notes say what they do not show.</span>
        <a href="#top">Back to top</a>
      </div>

      <div className="footer-word" aria-hidden="true">
        FALCON
      </div>
    </footer>
  );
}

export default function App() {
  useLayoutEffect(() => {
    const reduce = window.matchMedia('(prefers-reduced-motion: reduce)').matches;
    if (reduce) return;
    document.documentElement.classList.add('reveal-ready');
    const items = Array.from(document.querySelectorAll<HTMLElement>('[data-reveal]'));
    const io = new IntersectionObserver(
      (entries) => {
        for (const entry of entries) {
          if (entry.isIntersecting) {
            entry.target.classList.add('in');
            io.unobserve(entry.target);
          }
        }
      },
      { rootMargin: '0px 0px -6% 0px', threshold: 0.04 },
    );
    items.forEach((el) => io.observe(el));
    return () => io.disconnect();
  }, []);

  return (
    <>
      <a className="skip" href="#client">
        Skip to content
      </a>
      <Nav />
      <main>
        <Hero />
        <Tape />
        <Client />
        <Features />
        <Screens />
        <Performance />
        <Releases />
        <Start />
        <Status />
        <Faq />
        <DownloadBand />
      </main>
      <Footer />
    </>
  );
}
