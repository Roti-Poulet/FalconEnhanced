import { useCallback, useEffect, useRef, useState } from 'react';
import { call } from '../bridge';
import { Check, Copy, Folder, Refresh } from '../icons';

export function LogsPage() {
  const [text, setText] = useState('');
  const [copied, setCopied] = useState(false);
  const [loaded, setLoaded] = useState(false);
  const box = useRef<HTMLPreElement>(null);
  const load = useCallback(() => {
    call<{ text: string }>('getLog')
      .then((result) => setText(result.text))
      .catch(() => setText('The log could not be read.'))
      .finally(() => setLoaded(true));
  }, []);
  useEffect(() => {
    load();
    const timer = window.setInterval(load, 4000);
    return () => window.clearInterval(timer);
  }, [load]);
  useEffect(() => {
    if (box.current) box.current.scrollTop = box.current.scrollHeight;
  }, [text]);
  return (
    <div className="page">
      <header className="page-head">
        <div>
          <h1>Logs</h1>
          <p>What Falcon did: the newest lines are at the bottom. This page follows the log while the game runs.</p>
        </div>
      </header>
      <section className="card logs">
        <div className="logs-bar">
          <h2>Client log</h2>
          <div className="btn-row">
            <button className="btn small" onClick={load}>
              <Refresh size={14} /> Refresh
            </button>
            <button
              className="btn small"
              onClick={() => {
                if (navigator.clipboard?.writeText) void navigator.clipboard.writeText(text).catch(() => undefined);
                setCopied(true);
                window.setTimeout(() => setCopied(false), 1600);
              }}
            >
              {copied ? <Check size={14} /> : <Copy size={14} />} {copied ? 'Copied' : 'Copy'}
            </button>
            <button className="btn small" onClick={() => void call('openFolder', { which: 'logs' })}>
              <Folder size={14} /> Open folder
            </button>
          </div>
        </div>
        <pre className="log-view" ref={box} tabIndex={0}>
          {text || (loaded ? 'The log is empty.' : 'Loading…')}
        </pre>
      </section>
    </div>
  );
}
