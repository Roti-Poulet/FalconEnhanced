import { useCallback, useEffect, useRef, useState } from 'react';
import { call } from '../bridge';
import { Check, Cross, Download, Folder, Search, Sparkles, Spinner } from '../icons';
import type { LauncherState, ShaderListing, ShaderPackInfo } from '../types';
import { ErrorCard } from './ErrorCard';

interface ShaderPackCardProps {
  pack: ShaderPackInfo;
  state: LauncherState;
  onEnable: (id: string) => void;
  onRemove: (id: string) => void;
}

function ShaderPackCard({ pack, state, onEnable, onRemove }: ShaderPackCardProps) {
  const enabled = state.shaders.enabled === pack.id;
  return (
    <li className={`shader-pack ${pack.iris ? 'iris' : ''}`}>
      {pack.icon ? (
        <img className="shader-icon" src={pack.icon} alt="" width={64} height={64} draggable={false} />
      ) : (
        <span className="shader-icon placeholder" aria-hidden="true">
          <Sparkles size={26} />
        </span>
      )}
      <div className="shader-text">
        <div className="shader-head">
          <span className="shader-title">{pack.name}</span>
          {pack.author && <span className="shader-author">by {pack.author}</span>}
        </div>
        <p className="shader-desc">{pack.description || 'No description'}</p>
        <div className="shader-meta">
          {pack.version && <span>v{pack.version}</span>}
          {pack.iris && <span className="chip iris">Iris/OptiFine</span>}
        </div>
      </div>
      <div className="shader-action">
        {enabled ? (
          <button className="btn small installed" disabled title="Currently enabled">
            <Check size={14} /> Enabled
          </button>
        ) : (
          <button className="btn small brand" onClick={() => onEnable(pack.id)}>
            <Check size={14} /> Enable
          </button>
        )}
        <button className="btn small danger" onClick={() => onRemove(pack.id)} aria-label="Remove">
          <Cross size={14} /> Remove
        </button>
      </div>
    </li>
  );
}

interface ShaderListingCardProps {
  listing: ShaderListing;
  onInstall: (listing: ShaderListing) => void;
  busy: string | false;
}

function ShaderListingCard({ listing, onInstall, busy }: ShaderListingCardProps) {
  return (
    <li className="shader-pack">
      {listing.icon ? (
        <img className="shader-icon" src={listing.icon} alt="" width={64} height={64} draggable={false} />
      ) : (
        <span className="shader-icon placeholder" aria-hidden="true">
          <Sparkles size={26} />
        </span>
      )}
      <div className="shader-text">
        <div className="shader-head">
          <span className="shader-title">{listing.title}</span>
        </div>
        <p className="shader-desc">{listing.description || 'No description'}</p>
        <div className="shader-meta">
          <span>
            <Download size={13} /> {listing.downloads.toLocaleString()} downloads
          </span>
        </div>
      </div>
      <div className="shader-action">
        {busy ? (
          <button className="btn small" disabled>
            <Spinner size={14} /> Installing
          </button>
        ) : (
          <button className="btn small brand" onClick={() => onInstall(listing)}>
            <Download size={14} /> Install
          </button>
        )}
      </div>
    </li>
  );
}

export function ShadersPage({ state }: { state: LauncherState }) {
  const [text, setText] = useState('');
  const [tab, setTab] = useState<'installed' | 'modrinth'>('installed');
  const [listings, setListings] = useState<ShaderListing[]>([]);
  const [total, setTotal] = useState(0);
  const [loading, setLoading] = useState(false);
  const [error, setError] = useState<{ code?: string; message?: string } | null>(null);
  const [notice, setNotice] = useState<string | null>(null);
  const latest = useRef(0);
  // A state from an older native side (or a half-written one) may lack `shaders`: never let that blank the launcher.
  const shaders: LauncherState['shaders'] = state.shaders ?? { dir: '', gameVersion: '', installed: {}, busy: {}, enabled: '' };

  const search = useCallback((query: string) => {
    const mine = ++latest.current;
    setLoading(true);
    setError(null);
    call<{ hits: ShaderListing[]; total: number }>('searchShaders', { query })
      .then((result) => {
        if (mine !== latest.current) return;
        setListings(result.hits);
        setTotal(result.total);
        setLoading(false);
      })
      .catch((reason: Error & { code?: string }) => {
        if (mine !== latest.current) return;
        setError({ code: 'network', message: reason.message });
        setLoading(false);
      });
  }, []);

  useEffect(() => {
    const timer = window.setTimeout(() => search(text.trim()), text === '' ? 0 : 350);
    return () => window.clearTimeout(timer);
  }, [text, search]);

  const fail = (reason: Error) => setNotice(reason.message || 'Something went wrong.');

  const install = (listing: ShaderListing) => {
    setNotice(null);
    call('installShader', { projectId: listing.projectId, title: listing.title }).catch(fail);
  };

  const enable = (id: string) => {
    setNotice(null);
    call('enableShader', { id }).catch(fail);
  };

  const remove = (id: string) => {
    setNotice(null);
    call('removeShader', { id }).catch(fail);
  };

  const openFolder = () => {
    call('openFolder', { which: 'shaderpacks' });
  };

  const installedPacks = Object.values(shaders.installed);
  const more = listings.length < total;

  return (
    <div className="page">
      <header className="page-head">
        <div>
          <h1>Shaders</h1>
          <p>Full-screen effects for Falcon: its own native packs and Iris/OptiFine packs from Modrinth.</p>
        </div>
        <div className="page-head-actions">
          <button className="btn on-crimson" onClick={openFolder}>
            <Folder size={15} /> Open shader packs folder
          </button>
        </div>
      </header>

      <div className="stack">
        <section className="card toolbar">
          <div className="segmented" role="tablist" aria-label="Shader packs">
            <button className={`seg-btn ${tab === 'installed' ? 'active' : ''}`} role="tab" aria-selected={tab === 'installed'} onClick={() => setTab('installed')}>
              <Sparkles size={15} /> Installed ({installedPacks.length})
            </button>
            <button className={`seg-btn ${tab === 'modrinth' ? 'active' : ''}`} role="tab" aria-selected={tab === 'modrinth'} onClick={() => setTab('modrinth')}>
              <Search size={15} /> Modrinth ({total})
            </button>
          </div>
          {tab === 'modrinth' && (
            <label className="search">
              <Search size={15} />
              <input
                type="search"
                placeholder="Search shader packs on Modrinth…"
                value={text}
                onChange={(event) => setText(event.target.value)}
                spellCheck={false}
                aria-label="Search shader packs"
              />
            </label>
          )}
        </section>

        <p className="muted page-note">
          Packs come from <strong>Modrinth</strong> and are saved as .zip files in <span className="path">{shaders.dir}</span>.
        </p>

        {notice && (
          <div className="shaders-status" role="alert">
            {notice}
          </div>
        )}
        {error && <ErrorCard error={error} onRetry={() => search(text.trim())} />}

        {tab === 'installed' && installedPacks.length > 0 && (
          <ul className="content-list">
            {installedPacks.map((pack) => (
              <ShaderPackCard key={pack.id} pack={pack} state={state} onEnable={enable} onRemove={remove} />
            ))}
          </ul>
        )}
        {tab === 'modrinth' && listings.length > 0 && (
          <ul className="content-list">
            {listings.map((listing) => (
              <ShaderListingCard key={listing.projectId} listing={listing} onInstall={install} busy={shaders.busy[listing.projectId] || false} />
            ))}
          </ul>
        )}

        {loading && (
          <div className="list-status" role="status">
            <Spinner size={16} /> {listings.length === 0 ? 'Looking on Modrinth…' : 'Loading…'}
          </div>
        )}
        {!loading && !error && (tab === 'installed' ? installedPacks.length === 0 : listings.length === 0) && (
          <div className="list-status">
            {tab === 'installed'
              ? 'No shader packs installed. Download one from Modrinth or drop a .zip here.'
              : `No shader packs found${text ? ` for “${text}”` : ''}.`}
          </div>
        )}
        {!loading && tab === 'modrinth' && more && (
          <div className="btn-row list-more">
            <button className="btn" onClick={() => search(text.trim())}>
              Show more
            </button>
          </div>
        )}
      </div>
    </div>
  );
}
