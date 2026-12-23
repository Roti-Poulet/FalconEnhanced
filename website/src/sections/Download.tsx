import { downloads, downloadUrl } from '../data';
import { Download } from '../icons';
import { SectionHead } from '../ui';

export function DownloadBand() {
  return (
    <section className="download" id="download">
      <div className="container download-inner">
        <SectionHead index="09" label="Download" title="Take the client." lead="Free and open source. The launcher carries the client, so there is one file per system. Linux and macOS come with a SHA-256 file." />

        <div className="dl-grid" data-reveal>
          {downloads.map((d) => (
            <div className="dl" key={d.id}>
              <div className="dl-top">
                <h3 className="dl-platform">{d.platform}</h3>
                <span className="dl-size mono">{d.size}</span>
              </div>
              <p className="dl-systems">{d.systems}</p>
              <a className="dl-file mono" href={downloadUrl(d.file)} download>
                {d.file}
                <Download />
              </a>
              <p className="dl-note">{d.note}</p>
              <div className="dl-links">
                <a className="dl-get" href={downloadUrl(d.file)} download>
                  Download
                </a>
                {d.checksum ? (
                  <a className="dl-check mono" href={downloadUrl(`${d.file}.sha256`)}>
                    SHA-256
                  </a>
                ) : null}
              </div>
            </div>
          ))}
        </div>

        <p className="download-foot" data-reveal>
          You need a Microsoft account that owns Java Edition. Falcon contains no Minecraft assets or code; everything it draws comes from the copy of the game on your PC.
        </p>
      </div>
    </section>
  );
}
