import { useEffect, useRef, useState } from 'react';
import { InstancePage } from './components/InstancePage';
import { LogsPage } from './components/LogsPage';
import { ModsPage } from './components/ModsPage';
import { SettingsPage } from './components/SettingsPage';
import { Setup } from './components/Setup';
import { ShadersPage } from './components/ShadersPage';
import { SignIn } from './components/SignIn';
import { Sidebar } from './components/Sidebar';
import type { Page } from './components/Sidebar';
import { TitleBar } from './components/TitleBar';
import { useLauncher } from './hooks';
import { falconLogo } from './logo';

const pageFromHash = (): Page => {
  const hash = window.location.hash.replace('#', '');
  if (hash === 'settings' || hash === 'logs' || hash === 'mods' || hash === 'shaders') return hash;
  return 'home';
};

export default function App() {
  const state = useLauncher();
  const [page, setPage] = useState<Page>(pageFromHash);
  const content = useRef<HTMLDivElement>(null);
  const phase = state?.phase ?? 'boot';

  // Signing out (or in again) starts from the home page.
  useEffect(() => {
    if (phase === 'signin' || phase === 'setup') setPage('home');
  }, [phase]);

  // Each page starts at its top, like a new page.
  useEffect(() => {
    if (content.current) content.current.scrollTop = 0;
  }, [page]);

  if (!state || phase === 'boot') {
    return (
      <div className="app">
        <TitleBar />
        {/* Until the first state arrives (a few milliseconds): the same dark window with the logo, so nothing flashes. */}
        <div className="boot">
          <img src={falconLogo} alt="" width={64} height={64} draggable={false} />
          <div className="boot-bar">
            <div />
          </div>
        </div>
      </div>
    );
  }

  if (phase === 'home') {
    return (
      <div className="app">
        <TitleBar />
        <div className="body">
          <Sidebar page={page} onPage={setPage} account={state.account} running={state.game.status === 'running'} />
          <div className="content" ref={content}>
            {page === 'home' && <InstancePage state={state} />}
            {page === 'mods' && <ModsPage state={state} />}
            {page === 'shaders' && <ShadersPage state={state} />}
            {page === 'logs' && <LogsPage />}
            {page === 'settings' && <SettingsPage state={state} />}
          </div>
        </div>
      </div>
    );
  }

  return (
    <div className="app">
      <TitleBar />
      {phase === 'setup' ? <Setup state={state} /> : <SignIn state={state} />}
    </div>
  );
}
