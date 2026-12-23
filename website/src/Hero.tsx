import { REPO, VERSION, downloads, downloadUrl } from './data';
import { GitHub } from './icons';
import { Btn } from './ui';

export function Hero() {
  const win = downloads.find((d) => d.id === 'windows')!;

  return (
    <section className="hero" id="top">
      <div className="container hero-grid">
        <div className="hero-copy">
          <p className="kicker">Minecraft: Java Edition 26.4</p>
          <h1 className="hero-title">
            The game you know.
            <br />
            Rebuilt in C++.
          </h1>
          <p className="hero-lead">
            A native Minecraft: Java Edition client and its own launcher. No Java, the game’s own menus, and a world ready in seconds. It reads the copy of the game you own,
            and it is open source.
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
            <span className="meta-dot" />
            <span>{win.size}</span>
            <span className="meta-dot" />
            <a className="meta-link" href={REPO} target="_blank" rel="noreferrer">
              <GitHub />
              Source
            </a>
          </div>
          <p className="hero-fine">Needs a Microsoft account that owns Java Edition. Windows, Linux and macOS.</p>
        </div>

        <figure className="hero-card">
          <img src="/world.jpg" alt="A snowy hill above a lake, rendered by Falcon" width="1280" height="720" draggable={false} />
          <figcaption>
            <span>falcon.exe</span>
            <span>singleplayer · render distance 14</span>
          </figcaption>
        </figure>
      </div>
    </section>
  );
}
